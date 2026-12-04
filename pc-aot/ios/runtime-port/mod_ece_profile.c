/* SPDX-License-Identifier: GPL-3.0-only */
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif
#include "mod_ece_profile.h"
#include "mod_ece_race.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    const char *name;
    size_t size;
    const char *sha256;
} FileIdentity;

static const char *const character_assets[] = {"Meshes", "actors", "character", "character assets"};
enum { ASSET_DEPTH = sizeof character_assets / sizeof character_assets[0] };

typedef struct {
    const char *folder;
    FileIdentity file;
    SkyrimEcePartInfo info;
} PartIdentity;

#define ECE_HEAD_INFO {996, 124, 13, 12}
const SkyrimEcePartInfo skyrim_ece_profile_head_info = ECE_HEAD_INFO;

/* ECE 1.59 LE, 00 Main. The private-input test walks each entire ordinary
 * morph table, including the two files that have neither stock nose name.
 * These ordinals and negative results apply only to the exact file digest. */
static const PartIdentity parts[SKYRIM_ECE_PART_COUNT] = {
    [SKYRIM_ECE_PART_HEAD] = {NULL,
        {"FemaleHeadCharGen.tri", 803424, "39f940fcf6f2b3cb3f9ffefca09e5bc82ea676ec12251e4e61cf1abd5df09475"},
        ECE_HEAD_INFO},
    [SKYRIM_ECE_PART_EYES] = {NULL,
        {"EyesFemaleCharGen.tri", 48571, "1647decdc667dd725bf75af0561be570591181afc843203a96c6a2de66e815d7"},
        {176, 38, SKYRIM_ECE_MORPH_ABSENT, SKYRIM_ECE_MORPH_ABSENT}},
    [SKYRIM_ECE_PART_MOUTH] = {"Mouth",
        {"MouthHumanFCharGen.tri", 30723, "6d651ab2a21dd9356a81f58ab1d82157b5a09547d9bc591e7343f8065ebe16eb"},
        {141, 27, SKYRIM_ECE_MORPH_ABSENT, SKYRIM_ECE_MORPH_ABSENT}},
    [SKYRIM_ECE_PART_BROWS] = {"FaceParts",
        {"FemaleHeadBrowsCharGen.tri", 61621, "f626014f74aa20230f5c083e03c76ea9aec2bbd63ea2983b320d0473b39969f1"},
        {102, 89, 13, 12}},
    [SKYRIM_ECE_PART_MASK_LEFT] = {"FaceParts",
        {"FemaleHeadMaskLeftSideCharGen.tri", 122512, "d76f25391c9fb7896dc3860288ef74b934a20ea344a71f62e97c7a4b9878062a"},
        {150, 124, 13, 12}},
    [SKYRIM_ECE_PART_MASK_RIGHT] = {"FaceParts",
        {"FemaleHeadMaskRightSideCharGen.tri", 123324, "550a2ed70c4582bddc3613c2c121bed518fa9a812517a09126417be5aed24508"},
        {151, 124, 13, 12}},
#define ECE_EXTRA_PART(key, dir, file, path, size, sha, n, records, up, down, minus, plus) \
    [SKYRIM_ECE_PART_##key] = {dir, {file,size,sha}, {n,records,up,down}},
#include "ece_part_identities.h"
#undef ECE_EXTRA_PART
};
static const FileIdentity races = {
    "CME_VanillaRaces.ini", 2832, "694fb7b161e4df9857b3139e27c6376c0444a00c3fd42f4d202a9467927c3723"
};
static const FileIdentity common[] = {
    {"HumanRaces_Slider.ini", 31405, "efedb3ae0e1bd7a591b06a0b6316b19ad58ea31029f5df4caa766c3664054ea8"},
    {"baseHeadFemale.tri", 803424, "acb351463ee77cd7a68cbe227adc651f43490cb42ef405b43e5233a7a57fe57c"},
    {"CME_HeadFemale.tri", 564171, "0491beb8586d8ac705d7ca246a4890f9f826cb45e8b0382eb7ee2a557b28c312"},
    {"ECEHeadFemale.tri", 1344402, "0ef14130814522db82ead87331ba017a59b9cd27dafcdacc04bdd06e0a421508"},
    {"RANs_HeadFemale.tri", 468274, "9282f9667ffde39aba8e758fe1dc8d9e435a6883dccba8d27b38313d8518bd85"},
    {"femalehead.tri", 323838, "35319e40e7d801ec7d644c3a30db047b93228e4b0f1366c2438e840f6f1e3e47"},
};

static DIR *entries_of(int parent) {
    /* An independent descriptor leaves the caller's directory offset alone. */
    int scan = openat(parent, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (scan < 0) return NULL;
    DIR *entries = fdopendir(scan);
    if (!entries) close(scan);
    return entries;
}

static SkyrimEceProfileStatus open_child(int parent, const char *name, int flags, int *child) {
    DIR *entries = entries_of(parent);
    if (!entries) return SKYRIM_ECE_PROFILE_UNREADABLE;
    SkyrimEceProfileStatus result = SKYRIM_ECE_PROFILE_MISSING;
    char leaf[64];
    errno = 0;
    struct dirent *entry;
    while ((entry = readdir(entries))) {
        if (strcasecmp(name, entry->d_name)) continue;
        size_t length = strlen(entry->d_name);
        if (result == SKYRIM_ECE_PROFILE_MATCH || length >= sizeof leaf) {
            result = SKYRIM_ECE_PROFILE_UNREADABLE;
            break;
        }
        memcpy(leaf, entry->d_name, length + 1);
        result = SKYRIM_ECE_PROFILE_MATCH;
    }
    if (errno) result = SKYRIM_ECE_PROFILE_UNREADABLE;
    if (closedir(entries)) result = SKYRIM_ECE_PROFILE_UNREADABLE;
    if (result != SKYRIM_ECE_PROFILE_MATCH) return result;
    *child = openat(parent, leaf, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | flags);
    return *child < 0 ? SKYRIM_ECE_PROFILE_UNREADABLE : SKYRIM_ECE_PROFILE_MATCH;
}

static SkyrimEceProfileStatus open_directory(int root, const char *const *path, size_t count, int *directory) {
    if (!count) {
        *directory = dup(root);
        return *directory < 0 ? SKYRIM_ECE_PROFILE_UNREADABLE : SKYRIM_ECE_PROFILE_MATCH;
    }
    int current = root;
    for (size_t i = 0; i < count; ++i) {
        int next;
        SkyrimEceProfileStatus result = open_child(current, path[i], O_DIRECTORY, &next);
        if (current != root) close(current);
        if (result != SKYRIM_ECE_PROFILE_MATCH) return result;
        current = next;
    }
    *directory = current;
    return SKYRIM_ECE_PROFILE_MATCH;
}

static SkyrimEceProfileStatus check_default_ini_set(int cme) {
    DIR *entries = entries_of(cme);
    if (!entries) return SKYRIM_ECE_PROFILE_UNREADABLE;
    SkyrimEceProfileStatus result = SKYRIM_ECE_PROFILE_MATCH;
    errno = 0;
    struct dirent *entry;
    /* The release enumerates top-level *.ini files, including SliderScale.ini. */
    while ((entry = readdir(entries))) {
        const char *extension = strrchr(entry->d_name, '.');
        if (extension && !strcasecmp(extension, ".ini") && strcasecmp(entry->d_name, races.name)) {
            result = SKYRIM_ECE_PROFILE_NONDEFAULT;
            break;
        }
    }
    if (errno) result = SKYRIM_ECE_PROFILE_UNREADABLE;
    closedir(entries);
    return result;
}

static bool same_digest(const uint8_t actual[32], const char *expected) {
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < 32; ++i) {
        if (hex[actual[i] >> 4] != expected[2 * i] || hex[actual[i] & 15] != expected[2 * i + 1]) return false;
    }
    return true;
}

static SkyrimEceProfileStatus read_preview_file(int root, const char *const *folders, size_t depth,
    const FileIdentity *file, bool (*digest)(const void *, size_t, uint8_t[32]), uint8_t **out) {
    int directory, fd;
    SkyrimEceProfileStatus result = open_directory(root, folders, depth, &directory);
    if (result != SKYRIM_ECE_PROFILE_MATCH) return result;
    result = open_child(directory, file->name, O_NONBLOCK, &fd);
    close(directory);
    if (result != SKYRIM_ECE_PROFILE_MATCH) return result;

    struct stat st;
    uint8_t *bytes = NULL;
    result = SKYRIM_ECE_PROFILE_UNREADABLE;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode)) {
        if (st.st_size != (off_t)file->size) result = SKYRIM_ECE_PROFILE_NONDEFAULT;
        else bytes = malloc(file->size);
    }
    if (bytes) {
        size_t count = 0;
        while (count < file->size) {
            ssize_t n = read(fd, bytes + count, file->size - count);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            count += (size_t)n;
        }
        uint8_t hash[32], extra;
        ssize_t tail;
        do { tail = read(fd, &extra, 1); } while (tail < 0 && errno == EINTR);
        if (count == file->size && tail == 0 && digest(bytes, count, hash))
            result = same_digest(hash, file->sha256) ? SKYRIM_ECE_PROFILE_MATCH : SKYRIM_ECE_PROFILE_NONDEFAULT;
    }
    close(fd);
    if (result == SKYRIM_ECE_PROFILE_MATCH) *out = bytes;
    else free(bytes);
    return result;
}

static const struct {
    const char *name, *edid;
    SkyrimEceReferenceGroup group;
    uint32_t race_form;
} reference_races[] = {
    {"Nord", "NordRace", SKYRIM_ECE_REFERENCE_HUMAN, 0x13746}, {"Breton", "BretonRace", SKYRIM_ECE_REFERENCE_HUMAN, 0x13741},
    {"Imperial", "ImperialRace", SKYRIM_ECE_REFERENCE_HUMAN, 0x13744}, {"Redguard", "RedguardRace", SKYRIM_ECE_REFERENCE_HUMAN, 0x13748},
    {"YgNord", "YgNordRace", SKYRIM_ECE_REFERENCE_HUMAN, 0xff002894}, {"Dark Elf", "DarkElfRace", SKYRIM_ECE_REFERENCE_ELF, 0x13742},
    {"High Elf", "HighElfRace", SKYRIM_ECE_REFERENCE_ELF, 0x13743}, {"Wood Elf", "WoodElfRace", SKYRIM_ECE_REFERENCE_ELF, 0x13749},
    {"Orc", "OrcRace", SKYRIM_ECE_REFERENCE_ORC, 0x13747}
};

static int reference_race(const char *p, size_t size, bool edid) {
    if (edid && size > 7 && !strncasecmp(p+size-7, "Vampire", 7)) size -= 7;
    for (size_t i = 0; i < sizeof reference_races / sizeof *reference_races; ++i) {
        const char *name = edid ? reference_races[i].edid : reference_races[i].name;
        if (strlen(name) == size && !strncasecmp(p, name, size)) return (int)i;
    }
    return -1;
}

static int reference_sex(const char *p, const char *end) {
    if (p == end || (*p != '0' && *p != '1')) return -1;
    int sex = *p++ - '0';
    if (p != end) {
        if (*p++ != '.' || p == end) return -1;
        while (p != end && *p == '0') ++p;
    }
    return p == end ? sex : -1;
}

SkyrimEceReference skyrim_ece_reference(const char *slot, size_t size, unsigned count) {
    const SkyrimEceReference none = {0};
    if (!slot || !size || size > 1024 * 1024 || memchr(slot, 0, size) ||
        (count && count != 898 && count != 996)) return none;
    int sex = -1, race = -1;
    bool tagged = false;
    const char *end = slot + size;
    for (const char *p = slot; p < end;) {
        const char *lf = memchr(p, '\n', (size_t)(end - p)), *e = lf ? lf : end;
        while (e > p && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) --e;
        while (p < e && (*p == ' ' || *p == '\t')) ++p;
        const char *race_tag = "# SkyrimIOS race:", *label = "# character race:", *sex_tag = "# SkyrimIOS sex:";
        bool edid = (size_t)(e - p) >= strlen(race_tag) && !memcmp(p, race_tag, strlen(race_tag));
        if (edid || ((size_t)(e - p) >= strlen(label) && !memcmp(p, label, strlen(label)))) {
            p += strlen(edid ? race_tag : label);
            while (p < e && (*p == ' ' || *p == '\t')) ++p;
            int next = reference_race(p, (size_t)(e - p), edid);
            if (next < 0 || (race >= 0 && next != race)) return none;
            race = next;
            tagged |= edid;
        } else {
            bool sex_comment = (size_t)(e-p) >= strlen(sex_tag) && !memcmp(p, sex_tag, strlen(sex_tag));
            if (sex_comment) { p += strlen(sex_tag); tagged = true; }
            else {
                /* A present model declaration with no valid parsed count
                 * must never fall back to a legacy female reference. */
                if (!count && e-p >= 4 && !memcmp(p, "-800", 4)) {
                    const char *q = p+4;
                    while (q < e && (*q == ' ' || *q == '\t')) ++q;
                    if (q < e && *q == ',') return none;
                }
                if (p == e || *p++ != '1') goto next_line;
                while (p < e && (*p == ' ' || *p == '\t')) ++p;
                if (p == e || *p++ != ',') goto next_line;
            }
            while (p < e && (*p == ' ' || *p == '\t')) ++p;
            int next = reference_sex(p, e);
            if (next < 0 || (sex >= 0 && next != sex)) return none;
            sex = next;
        }
next_line:
        p = lf ? lf + 1 : end;
    }
    if (tagged && (race < 0 || (sex < 0 && !count))) return none;
    unsigned vertices = sex < 0 ? (count ? count : 996) : (sex ? 996 : 898);
    if (count && vertices != count) return none;
    SkyrimEceReferenceGroup group = race >= 0 ? reference_races[race].group : SKYRIM_ECE_REFERENCE_HUMAN;
    /* Keep the stock-slider path for legacy values with no model. A
     * numbered topology alone cannot establish the source of a sculpt. */
    uint32_t race_form = race >= 0 ? reference_races[race].race_form : (!count && vertices == 996 ? 0x13746 : 0);
    uint32_t head = skyrim_ece_preset_head(race_form, vertices == 996);
    return (SkyrimEceReference){group, vertices, head == 0x51623, head};
}

SkyrimEcePartInfo skyrim_ece_reference_head_info(SkyrimEceReference reference) {
    if (reference.group == SKYRIM_ECE_REFERENCE_UNKNOWN) return (SkyrimEcePartInfo){0};
    if (reference.vertices == 898) return (SkyrimEcePartInfo){898, 134, 13, 12};
    return reference.vertices == 996 ? skyrim_ece_profile_head_info : (SkyrimEcePartInfo){0};
}

bool skyrim_ece_profile_ygnord(int data, bool (*digest)(const void *, size_t, uint8_t[32])) {
    static const FileIdentity plugin = {"EnhancedCharacterEdit.esp",947300,
        "5eeeb241ac7cbe62d6b33c3b6fb7fc46e4e74bd5c6a99662e8bdee79bfaef50f"};
    uint8_t *bytes = NULL;
    if (data<0 || !digest) return false;
    bool match = read_preview_file(data,NULL,0,&plugin,digest,&bytes) == SKYRIM_ECE_PROFILE_MATCH;
    free(bytes);
    return match;
}

bool skyrim_ece_profile_vertex_table(int data,bool (*digest)(const void *,size_t,uint8_t[32]),uint8_t **out,size_t *length) {
    static const char *const settings[] = {"Meshes", "CharacterMakingExtender", "commonTriRaces"};
    static const FileIdentity table = {"commonTri_vertexList.txt",149131,"14af0a0a99dc1f447307201c86de043ba7bcad3fdd7f7b27ede29cf75389ce37"};
    if (data<0 || !digest || !out || !length) return false;
    if (read_preview_file(data,settings,3,&table,digest,out)!=SKYRIM_ECE_PROFILE_MATCH) return false;
    *length=table.size;
    return true;
}
bool skyrim_ece_profile_vertex_table_matches(int data,bool (*digest)(const void *,size_t,uint8_t[32])) {
    uint8_t *bytes=NULL;
    size_t length=0;
    bool ok=skyrim_ece_profile_vertex_table(data,digest,&bytes,&length);
    free(bytes);
    return ok;
}

static SkyrimEceProfileStatus read_reference_sliders(int data, SkyrimEceReferenceGroup group,
    bool (*digest)(const void *, size_t, uint8_t[32]), uint8_t **ini, size_t *length) {
    static const char *const settings[] = {"Meshes", "CharacterMakingExtender", "commonTriRaces"};
    static const FileIdentity elf = {"ElfRaces_Slider.ini",28644,"63d20a0e54825c3ef5d38c3758a2c045d774caf24924d3dc08e6389f96d93471"};
    static const FileIdentity orc = {"OrcRaces_Slider.ini",31072,"dd49fe22a4e234ba649ec878b3770d9e68204ad342f8f194a7f0c8e89e11ccaf"};
    if (data < 0 || !digest || group < SKYRIM_ECE_REFERENCE_HUMAN || group > SKYRIM_ECE_REFERENCE_ORC)
        return SKYRIM_ECE_PROFILE_NONDEFAULT;
    const FileIdentity *sliders = group == SKYRIM_ECE_REFERENCE_ELF ? &elf :
        group == SKYRIM_ECE_REFERENCE_ORC ? &orc : &common[0];
    *length = sliders->size;
    return read_preview_file(data, settings, 3, sliders, digest, ini);
}

bool skyrim_ece_profile_slider_matches(int data, SkyrimEceReferenceGroup group,
    bool (*digest)(const void *, size_t, uint8_t[32])) {
    uint8_t *ini = NULL;
    size_t length;
    SkyrimEceProfileStatus status = read_reference_sliders(data, group, digest, &ini, &length);
    free(ini);
    return status == SKYRIM_ECE_PROFILE_MATCH;
}


/* Read only the deployed, ordinary translation dictionary. The stock
 * English fallback is supplied by the same user's package. */
int skyrim_ece_profile_text_fd(int data,const char *language) {
    static const char *const path[]={"Interface","Translations"};
    static const char *const langs[]={"english","japanese","arabic","spanish","french"};
    bool ok=false;
    for (unsigned i=0;i<sizeof langs/sizeof *langs;++i) if(!strcmp(language,langs[i])) ok=true;
    int directory,fd;
    if(!ok || open_directory(data,path,2,&directory)!=SKYRIM_ECE_PROFILE_MATCH) return -1;
    char leaf[64]="CharacterMakingExtender_";
    strcat(leaf,language);strcat(leaf,".txt");
    SkyrimEceProfileStatus status=open_child(directory,leaf,O_NONBLOCK,&fd);close(directory);
    if(status!=SKYRIM_ECE_PROFILE_MATCH) return -1;
    struct stat sb;
    if(fstat(fd,&sb) || !S_ISREG(sb.st_mode) || sb.st_size<=0 || sb.st_size>512*1024) {close(fd);return -1;}
    return fd;
}
/* The optional ECE installer replaces the top-level assignment. Other
 * extensions do not prove that the optional rule table is active. */
static const FileIdentity more_body_assignment={"CME_VanillaRaces.ini",2873,
    "6d43e6b4f2c87eb7b8b20710ef16f04aaf8ca3678eba25a734e90ea5c40179b4"};
/* Extra files must not redirect an established assignment. Both official
 * SliderScale options double the bounds of types 0,2,3,5 in LE. */
unsigned skyrim_ece_profile_slider_options(int data,bool (*digest)(const void *,size_t,uint8_t[32]),unsigned *step) {
    if(step) *step=1;
    static const FileIdentity scaled[]={
        {"SliderScale.ini",22,"5d882691c77d4d172f6263c97d73765ccc6a6cc5b47e70686cc1b01133e79f76"},
        {"SliderScale.ini",133,"9a1f4a196ff18e89dbdcacce63c57d3932aa954fc51d45144ddc280cf9be0aea"}};
    static const char *const folders[]={"Meshes","CharacterMakingExtender"};
    int fd;
    if (data<0 || !digest || open_directory(data,folders,2,&fd)!=SKYRIM_ECE_PROFILE_MATCH) return false;
    DIR *entries=entries_of(fd);
    if (!entries) {close(fd);return false;}
    errno=0;
    bool ok=true,scale=false;
    struct dirent *entry;
    while ((entry=readdir(entries))) {
        const char *ext=strrchr(entry->d_name,'.');
        if (!ext || strcasecmp(ext,".ini") || !strcasecmp(entry->d_name,races.name)) continue;
        if (!strcasecmp(entry->d_name,"SliderScale.ini") && !scale) scale=true;
        else {ok=false;break;}
    }
    if(errno) ok=false;
    closedir(entries);close(fd);
    if(!ok || !scale) return ok;
    for (unsigned i=0;i<sizeof scaled/sizeof *scaled;++i) {
        uint8_t *bytes=NULL;
        SkyrimEceProfileStatus result=read_preview_file(data,folders,2,&scaled[i],digest,&bytes);
        free(bytes);
        if(result==SKYRIM_ECE_PROFILE_MATCH) {if(step) *step=i+1;return 2;}
    }
    return false;
}
unsigned skyrim_ece_profile_body_scale(int data,bool (*digest)(const void *,size_t,uint8_t[32])) {
    return skyrim_ece_profile_slider_options(data,digest,NULL);
}
bool skyrim_ece_profile_beast_body(int data,bool (*digest)(const void *,size_t,uint8_t[32]),
                                   uint8_t **out,size_t *size) {
    static const char *const path[]={"Meshes","CharacterMakingExtender","commonTriRaces"};
    static const FileIdentity beast={"unSupportedRaces_Slider.ini",3991,
        "845d200015531e8db14e50aae401828dacafb21eddce98775969b5888b43e48d"};
    if (!digest || !out || !size) return false;
    if (!skyrim_ece_profile_body_scale(data,digest)) return false;
    uint8_t *check=NULL;
    SkyrimEceProfileStatus status=read_preview_file(data,path,2,&races,digest,&check);
    if (status!=SKYRIM_ECE_PROFILE_MATCH) status=read_preview_file(data,path,2,&more_body_assignment,digest,&check);
    free(check);
    if(status!=SKYRIM_ECE_PROFILE_MATCH || read_preview_file(data,path,3,&beast,digest,out)!=SKYRIM_ECE_PROFILE_MATCH)
        return false;
    *size=beast.size;return true;
}
bool skyrim_ece_profile_more_body(int data,SkyrimEceReferenceGroup group,
    bool (*digest)(const void *,size_t,uint8_t[32]),uint8_t **out,size_t *length) {
    static const char *const folders[]={"Meshes","CharacterMakingExtender","commonTriRaces"};
    static const FileIdentity settings[]={
        {"MBS_HumanRaces_Slider.ini",53097,"ab54d31764915f0dab3df947621cd7f18548fbdc8dc3ce7feddf619a3d77c636"},
        {"MBS_ElfRaces_Slider.ini",49454,"4a86be96d8110c9e75349d4bf2fcdc4d27fa44d9a2f4938dadec99bb7bef27b2"},
        {"MBS_OrcRaces_Slider.ini",52954,"56851492c9322eabc3aaacc905c7d0fa6f66b0235122a518b89094f008570f7a"}};
    if (!out || !length || group<SKYRIM_ECE_REFERENCE_HUMAN || group>SKYRIM_ECE_REFERENCE_ORC ||
        !skyrim_ece_profile_body_scale(data,digest)) return false;
    uint8_t *assignment=NULL;
    SkyrimEceProfileStatus status=read_preview_file(data,folders,2,&more_body_assignment,digest,&assignment);free(assignment);
    if (status!=SKYRIM_ECE_PROFILE_MATCH) return false;
    const FileIdentity *f=&settings[group-SKYRIM_ECE_REFERENCE_HUMAN];
    if (read_preview_file(data,folders,3,f,digest,out)!=SKYRIM_ECE_PROFILE_MATCH) return false;
    *length=f->size;return true;
}

bool skyrim_ece_profile_body_assignment(int data, bool (*digest)(const void *, size_t, uint8_t[32])) {
    static const char *const folders[] = {"Meshes","CharacterMakingExtender"};
    if (!skyrim_ece_profile_body_scale(data,digest)) return false;
    uint8_t *bytes=NULL;
    SkyrimEceProfileStatus status=read_preview_file(data,folders,2,&races,digest,&bytes);
    free(bytes);
    return status == SKYRIM_ECE_PROFILE_MATCH;
}

/* A signed assignment names the target and all extension sources. Resolve
 * only those leaves in the deployed profile, preserving their file order.
 * A missing source and a present file with no matching morph are distinct. */
static const FileIdentity named_sources[] = {
#include "ece_named_source_ids.h"
};

static int compare_source_name(const void *key, const void *row) {
    return strcasecmp(key, ((const FileIdentity *)row)->name);
}

static char *next_component(char **rest, char delimiter) {
    char *value=*rest;
    if (!value) return NULL;
    char *end=strchr(value,delimiter);
    if (end) { *end=0; *rest=end+1; }
    else *rest=NULL;
    while (*value==' ' || *value=='\t') ++value;
    end=value+strlen(value);
    while (end>value && (end[-1]==' ' || end[-1]=='\t' || end[-1]=='\r')) --end;
    *end=0;
    return value;
}

bool skyrim_ece_profile_part_assets(int data,unsigned group,bool female,SkyrimEcePart part,
                                    bool (*digest)(const void *,size_t,uint8_t[32]),
                                    SkyrimEceNamedAssets *out,unsigned *sources,unsigned *vertices) {
    if (!out || !sources || !vertices || !digest || data<0 ||
        group<SKYRIM_ECE_REFERENCE_HUMAN || group>SKYRIM_ECE_REFERENCE_ORC ||
        part<=SKYRIM_ECE_PART_UNKNOWN || part>=SKYRIM_ECE_PART_COUNT) return false;
    SkyrimEceNamedAssets files={0};
    if (skyrim_ece_profile_body_assignment(data,digest)) {
        if (read_reference_sliders(data,group,digest,&files.data[0],&files.size[0])!=SKYRIM_ECE_PROFILE_MATCH)
            return false;
    } else if (!skyrim_ece_profile_more_body(data,group,digest,&files.data[0],&files.size[0])) return false;
    const FileIdentity *extra[SKYRIM_ECE_NAMED_ASSETS-2];
    unsigned count=0;
    bool found=false, valid=true;
    for (size_t pos=0;pos<files.size[0] && valid;) {
        size_t end=pos;
        while (end<files.size[0] && files.data[0][end]!='\n') ++end;
        char line[1025];
        size_t n=end-pos;
        if (n>=sizeof line) { valid=false; break; }
        memcpy(line,files.data[0]+pos,n);
        line[n]=0;
        pos=end+1;
        char *rest=line;
        const char *key=next_component(&rest,'=');
        if (strcasecmp(key,female?"Files":"mFiles")) continue;
        const char *target=next_component(&rest,',');
        if (!target || strncasecmp(target,"Data",4) || (target[4]!='/' && target[4]!='\\')) continue;
        if (skyrim_ece_profile_part(target+5,strlen(target+5),false)!=part) continue;
        if (found) { valid=false; break; }
        found=true;
        while (rest) {
            const char *name=next_component(&rest,',');
            if (count==sizeof extra/sizeof extra[0]) { valid=false; break; }
            const FileIdentity *pin=bsearch(name,named_sources,sizeof named_sources/sizeof named_sources[0],
                                            sizeof named_sources[0],compare_source_name);
            if (!pin) { valid=false; break; }
            extra[count++]=pin;
        }
    }
    const PartIdentity *target=&parts[part];
    const char *dir[]={character_assets[0],character_assets[1],character_assets[2],character_assets[3],target->folder};
    const char *extensions[]={"Meshes","CharacterMakingExtender","commonTriRaces"};
    if (found && valid && count) {
        valid=read_preview_file(data,dir,target->folder ? 5 : 4,&target->file,digest,&files.data[1])==SKYRIM_ECE_PROFILE_MATCH;
        files.size[1]=target->file.size;
        for (unsigned i=0;valid && i<count;++i) {
            valid=read_preview_file(data,extensions,3,extra[i],digest,&files.data[i+2])==SKYRIM_ECE_PROFILE_MATCH;
            files.size[i+2]=extra[i]->size;
        }
    } else valid=false;
    if (!valid) {
        for (unsigned i=0;i<SKYRIM_ECE_NAMED_ASSETS;++i) free(files.data[i]);
        return false;
    }
    *out=files;
    *sources=count+1;
    *vertices=target->info.vertices;
    return true;
}

SkyrimEceProfileStatus skyrim_ece_profile_reference_assets(int data, SkyrimEceReference reference,
    bool (*digest)(const void *, size_t, uint8_t[32]), SkyrimEcePreviewAssets *out) {
    if (!out) return SKYRIM_ECE_PROFILE_UNREADABLE;
    *out = (SkyrimEcePreviewAssets){0};
    if (data < 0 || !digest) return SKYRIM_ECE_PROFILE_UNREADABLE;
    uint8_t *ini = NULL, *tri = NULL;
    if (reference.group < SKYRIM_ECE_REFERENCE_HUMAN || reference.group > SKYRIM_ECE_REFERENCE_ORC ||
        (reference.vertices != 898 && reference.vertices != 996)) return SKYRIM_ECE_PROFILE_NONDEFAULT;
    const FileIdentity *head = &parts[reference.vertices == 898 ? SKYRIM_ECE_PART_MALE_HEAD : SKYRIM_ECE_PART_HEAD].file;
    size_t length;
    SkyrimEceProfileStatus result = read_reference_sliders(data, reference.group, digest, &ini, &length);
    if (result != SKYRIM_ECE_PROFILE_MATCH) return result;
    result = read_preview_file(data, character_assets, ASSET_DEPTH, head, digest, &tri);
    if (result != SKYRIM_ECE_PROFILE_MATCH) { free(ini); return result; }
    *out = (SkyrimEcePreviewAssets){.ini=ini, .tri=tri, .ini_size=length, .tri_size=head->size};
    return SKYRIM_ECE_PROFILE_MATCH;
}

SkyrimEceProfileStatus skyrim_ece_profile_preview_assets(int data,
    bool (*digest)(const void *, size_t, uint8_t[32]), SkyrimEcePreviewAssets *out) {
    return skyrim_ece_profile_reference_assets(data, (SkyrimEceReference){SKYRIM_ECE_REFERENCE_HUMAN,996,true,0x51623}, digest, out);
}

static SkyrimEceProfileStatus check_file(int directory, const FileIdentity *file, SkyrimEceProfileDigest digest,
                                         int *retain, struct stat *identity) {
    int fd;
    SkyrimEceProfileStatus result = open_child(directory, file->name, O_NONBLOCK, &fd);
    if (result != SKYRIM_ECE_PROFILE_MATCH) return result;
    struct stat st;
    uint8_t actual[32];
    if (fstat(fd, &st) || !S_ISREG(st.st_mode)) {
        result = SKYRIM_ECE_PROFILE_UNREADABLE;
    } else if (st.st_size != (off_t)file->size) {
        result = SKYRIM_ECE_PROFILE_NONDEFAULT;
    } else if (!digest(fd, file->size, actual)) {
        result = SKYRIM_ECE_PROFILE_UNREADABLE;
    } else if (!same_digest(actual, file->sha256)) {
        result = SKYRIM_ECE_PROFILE_NONDEFAULT;
    }
    if (result == SKYRIM_ECE_PROFILE_MATCH && retain) {
        // Record the metadata from before the digest to validate the retained file.
        *identity = st;
        *retain = fd;
    } else close(fd);
    return result;
}

static SkyrimEceProfileStatus check_profile(int data, SkyrimEceProfileDigest digest,
                                            int *face_fd, struct stat *identity) {
    static const char *const cme_path[] = {"Meshes", "CharacterMakingExtender"};
    if (data < 0 || !digest) return SKYRIM_ECE_PROFILE_UNREADABLE;
    int directory;
    SkyrimEceProfileStatus result = open_directory(data, character_assets, ASSET_DEPTH, &directory);
    if (result != SKYRIM_ECE_PROFILE_MATCH) return result;
    result = check_file(directory, &parts[SKYRIM_ECE_PART_HEAD].file, digest, face_fd, identity);
    close(directory);
    if (result != SKYRIM_ECE_PROFILE_MATCH) return result;

    int cme;
    result = open_directory(data, cme_path, 2, &cme);
    if (result != SKYRIM_ECE_PROFILE_MATCH) return result;
    result = check_default_ini_set(cme);
    if (result == SKYRIM_ECE_PROFILE_MATCH) result = check_file(cme, &races, digest, NULL, NULL);
    if (result == SKYRIM_ECE_PROFILE_MATCH) result = open_child(cme, "commonTriRaces", O_DIRECTORY, &directory);
    close(cme);
    if (result != SKYRIM_ECE_PROFILE_MATCH) return result;
    for (size_t i = 0; i < sizeof common / sizeof common[0] && result == SKYRIM_ECE_PROFILE_MATCH; ++i) {
        result = check_file(directory, &common[i], digest, NULL, NULL);
    }
    close(directory);
    return result;
}

SkyrimEceProfileStatus skyrim_ece_profile_check_female_nord(int data, SkyrimEceProfileDigest digest) {
    return check_profile(data, digest, NULL, NULL);
}

SkyrimEceProfileStatus skyrim_ece_profile_open_female_nord(int data, SkyrimEceProfileDigest digest, int *face_fd, struct stat *identity) {
    if (!face_fd || !identity) return SKYRIM_ECE_PROFILE_UNREADABLE;
    int retained = -1;
    const SkyrimEceProfileStatus result = check_profile(data, digest, &retained, identity);
    if (result != SKYRIM_ECE_PROFILE_MATCH && retained >= 0) {
        close(retained);
        retained = -1;
    }
    *face_fd = retained;
    return result;
}

static char lower_ascii(char c) {
    return c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c;
}

static bool part_component(const char *path, size_t length, size_t *offset, const char *name, bool folder) {
    size_t i = *offset;
    for (; *name; ++name, ++i)
        if (i == length || lower_ascii(path[i]) != lower_ascii(*name)) return false;
    if (!folder) return i == length;
    if (i == length || (path[i] != '/' && path[i] != '\\')) return false;
    *offset = i + 1;
    return true;
}

SkyrimEcePart skyrim_ece_profile_part(const char *path, size_t length, bool relative) {
    if (!path || !length || length >= SKYRIM_ECE_PART_PATH_LIMIT) return SKYRIM_ECE_PART_UNKNOWN;
    size_t prefix = 0;
    for (size_t i = relative ? 1 : 0; i < ASSET_DEPTH; ++i)
        if (!part_component(path, length, &prefix, character_assets[i], true)) return SKYRIM_ECE_PART_UNKNOWN;
    for (unsigned id = SKYRIM_ECE_PART_HEAD; id < SKYRIM_ECE_PART_COUNT; ++id) {
        size_t pos = prefix;
        if (parts[id].folder && !part_component(path, length, &pos, parts[id].folder, true)) continue;
        if (part_component(path, length, &pos, parts[id].file.name, false)) return (SkyrimEcePart)id;
    }
    return SKYRIM_ECE_PART_UNKNOWN;
}

static bool part_unchanged(int fd, const struct stat *before) {
    struct stat after;
    if (fstat(fd, &after) || after.st_dev != before->st_dev || after.st_ino != before->st_ino ||
        after.st_mode != before->st_mode || after.st_nlink != before->st_nlink || after.st_size != before->st_size)
        return false;
#ifdef __APPLE__
    struct timespec m = before->st_mtimespec, c = before->st_ctimespec, am = after.st_mtimespec, ac = after.st_ctimespec;
#else
    struct timespec m = before->st_mtim, c = before->st_ctim, am = after.st_mtim, ac = after.st_ctim;
#endif
    return m.tv_sec == am.tv_sec && m.tv_nsec == am.tv_nsec && c.tv_sec == ac.tv_sec && c.tv_nsec == ac.tv_nsec;
}

SkyrimEceProfileStatus skyrim_ece_profile_open_part(int data, SkyrimEceProfileDigest digest, SkyrimEcePart part,
                                                   int *fd, struct stat *identity, SkyrimEcePartInfo *info) {
    if (fd) *fd = -1;
    if (identity) memset(identity, 0, sizeof *identity);
    if (info) *info = (SkyrimEcePartInfo){0, 0, SKYRIM_ECE_MORPH_UNKNOWN, SKYRIM_ECE_MORPH_UNKNOWN};
    if (data < 0 || !digest || !fd || !identity || !info) return SKYRIM_ECE_PROFILE_UNREADABLE;
    if (part <= SKYRIM_ECE_PART_UNKNOWN || part >= SKYRIM_ECE_PART_COUNT) return SKYRIM_ECE_PROFILE_NONDEFAULT;
    const PartIdentity *pin = &parts[part];
    /* The deployed view must stay stable. Retain parents from before each
     * scan to detect replacement or a new case alias during hashing. */
    int dirs[ASSET_DEPTH + 2] = {data}, retained = -1;
    struct stat parents[ASSET_DEPTH + 2], file;
    const size_t depth = ASSET_DEPTH + (pin->folder != NULL);
    size_t i = 0;
    SkyrimEceProfileStatus result;
    for (;;) {
        if (fstat(dirs[i], &parents[i]) || !S_ISDIR(parents[i].st_mode) ||
            parents[i].st_dev != parents[0].st_dev) {
            result = SKYRIM_ECE_PROFILE_UNREADABLE;
            break;
        }
        if (i == depth) {
            result = check_file(dirs[i], &pin->file, digest, &retained, &file);
            break;
        }
        const char *folder = i < ASSET_DEPTH ? character_assets[i] : pin->folder;
        result = open_child(dirs[i], folder, O_DIRECTORY, &dirs[i + 1]);
        if (result != SKYRIM_ECE_PROFILE_MATCH) break;
        ++i;
    }
    for (;;) {
        if (result == SKYRIM_ECE_PROFILE_MATCH && !part_unchanged(dirs[i], &parents[i]))
            result = SKYRIM_ECE_PROFILE_UNREADABLE;
        if (i == 0) break;
        if (close(dirs[i--])) result = SKYRIM_ECE_PROFILE_UNREADABLE;
    }
    if (result == SKYRIM_ECE_PROFILE_MATCH &&
        (file.st_dev != parents[0].st_dev || file.st_nlink != 1 || !part_unchanged(retained, &file) ||
         lseek(retained, 0, SEEK_SET) != 0))
        result = SKYRIM_ECE_PROFILE_UNREADABLE;
    if (result == SKYRIM_ECE_PROFILE_MATCH) {
        *fd = retained;
        *identity = file;
        *info = pin->info;
    } else if (retained >= 0) close(retained);
    return result;
}
