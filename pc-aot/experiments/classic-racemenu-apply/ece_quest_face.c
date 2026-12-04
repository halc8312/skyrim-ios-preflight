/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_quest_face.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *begin, *value, *end;
    int id;
} QuestRow;

static bool digit(char c) { return c >= '0' && c <= '9'; }
static bool unsigned_number(const char *s, const char *end, uint32_t limit, uint32_t *value) {
    if (s == end) return false;
    uint32_t n = 0;
    while (s < end) {
        if (!digit(*s)) return false;
        unsigned d = (unsigned)(*s++ - '0');
        if (d > limit || n > (limit - d) / 10) return false;
        n = n * 10 + d;
    }
    *value = n;
    return true;
}

static bool decimal(const char *s, const char *end) {
    if (s < end && (*s == '-' || *s == '+')) ++s;
    if (s == end || !digit(*s)) return false;
    while (s < end && digit(*s)) ++s;
    if (s < end && *s == '.') {
        ++s;
        if (s == end || !digit(*s)) return false;
        while (s < end && digit(*s)) ++s;
    }
    if (s < end && (*s == 'e' || *s == 'E')) {
        ++s;
        if (s < end && (*s == '-' || *s == '+')) ++s;
        if (s == end || !digit(*s)) return false;
        while (s < end && digit(*s)) ++s;
    }
    return s == end;
}

/* The cursor starts at the comma preceding each pair. */
static bool row(const char **cursor, const char *end, QuestRow *r) {
    const char *s = *cursor;
    r->begin = s;
    if (s == end || *s++ != ',') return false;
    const bool negative = s < end && *s == '-';
    if (negative) ++s;
    const char *comma = memchr(s, ',', (size_t)(end - s));
    uint32_t id;
    if (!comma || !unsigned_number(s, comma, INT32_MAX, &id)) return false;
    r->id = negative ? -(int)id : (int)id;
    s = comma + 1;
    while (s < end && *s == ' ') ++s;
    if (s >= end) return false;
    r->value = s;
    r->end = memchr(s, ',', (size_t)(end - s));
    if (!r->end) r->end = end;
    *cursor = r->end;
    return decimal(s, r->end);
}

static const char wire[] = "version,2";
static const char header[] = "# CharacterMakingExtender face data\n# version: 2.0\n# 'uniqueID, value' pair\n";

/* IDs and neutral-distance limits in ECE 1.59's optional skeleton INIs.
 * Only an installed, structurally validated assignment enables an edit. */
static const struct { uint16_t id, limit; } extra_slots[] = {
    {1300,10},{1301,10},{1302,10},{1303,10},{1304,10},{1305,10},{1306,10},{1307,10},{1308,10},
    {1309,10},{1310,100},{1311,100},{1313,10},{1314,10},{1315,10},{1316,10},{1317,10},{1318,10},
    {1320,100},{1321,100},{1322,100},{1323,100},{1324,100},{1325,100},{1326,100},{1327,100},{1328,100},
    {1329,100},{1330,10},{1331,100},{1332,10},{1333,100},{1334,10},{1335,100},{1336,100},{1337,100},
    {1338,100},{1339,100},{1340,100},{1341,100},{1342,100},{1343,100},{1344,100},{1345,100},{1346,100},
    {1347,100},{1348,100},{1349,100},{1351,200},{1352,200},{1353,200},{1357,200},{1358,200},{1359,200},
    {1360,100},{1361,100},{1362,100},{1363,300},{1364,300},{1365,300},{1366,100},{1367,100},{1368,100},
    {1369,300},{1370,300},{1371,300},{1376,400},{1377,400},{1378,400},{1379,99},{1380,99},{1381,100},
    {1382,30},{1383,50},{1384,10},{1385,10},{2000,90},{2001,90},{2004,100},{2005,100},{2006,100},
    {2007,40},{2008,40},{2009,40},{2010,40},{2011,40},{2012,40},{2013,40},{2014,40},{2020,20},
    {2021,99},{2022,99},{2023,99},{2024,99},{2025,99},{2026,99},{2027,99},{2028,99},{2029,99},
    {2030,99},{2031,99},{2032,99},{2033,99},{2034,99},{2038,99},{2039,99},{2040,100},{2041,100},
    {2042,100},{2044,100},{2045,100},{2046,100},{2050,100},{2051,100},{2052,100},{2054,100},{2055,100},
    {2056,100},{2060,100},{2061,100},{2062,100},{2064,100},{2065,100},{2066,100},{2070,100},{2071,100},
    {2072,100},{2074,100},{2075,100},{2076,100},{2080,100},{2081,100},{2082,100},{2084,100},{2085,100},
    {2086,100},{2090,100},{2091,100},{2092,100},{2094,100},{2095,100},{2096,100},{2100,100},{2101,100},
    {2102,100},{2104,100},{2105,100},{2106,100},{2110,100},{2111,100},{2112,100},{2113,100},{2114,100},
    {2115,100},{2116,100},{2117,100},{2118,100},{2120,40},{2121,40},{2122,40},{2123,40},{2124,40},
    {2125,40},{2126,40},{2200,20},{2220,90},{2221,90},{2222,90},{2223,90},{2224,90},{2225,90},
};
_Static_assert(sizeof extra_slots/sizeof *extra_slots==ECE_BODY_EXTRA,"slot count");
int ece_body_extra_index(unsigned id) {
    unsigned lo=0, hi=ECE_BODY_EXTRA;
    while (lo<hi) {
        unsigned mid=lo+(hi-lo)/2;
        if (extra_slots[mid].id<id) lo=mid+1;
        else hi=mid;
    }
    return lo<ECE_BODY_EXTRA && extra_slots[lo].id==id ? (int)lo : -1;
}
int ece_body_limit(unsigned id) {
    switch (id) {
        case 902: case 905: case 908: case 914: case 915: return 20;
        case 903: return 100;
        case 904: return 10;
        case 909: return 99;
        case 911: case 912: return 90;
        default: { int i=ece_body_extra_index(id); return i<0 ? 0 : extra_slots[i].limit; }
    }
}

static void read_body_row(EceBodySliders *body, const QuestRow *row) {
    int extra=ece_body_extra_index((unsigned)row->id);
    if (extra>=0) {
        EceExtraBody *e=&body->extra;
        size_t n=(size_t)(row->end-row->value);
        char token[64];
        if (e->state[extra]==2) return;
        if (n && n<sizeof token) {
            memcpy(token,row->value,n); token[n]=0;
            char *end;
            float value=strtof(token,&end);
            if (end==token+n && isfinite(value) && fabsf(value)<=extra_slots[extra].limit/50.f &&
                (!e->state[extra] || e->value[extra]==value)) {
                if (!e->state[extra]) ++e->count;
                e->state[extra]=1; e->value[extra]=value; return;
            }
        }
        if (e->state[extra]==1) --e->count;
        e->state[extra]=2;
        return;
    }
    unsigned index = (unsigned)row->id - ECE_BODY_FIRST_ID;
    uint16_t bit = (uint16_t)(1u << index);
    if (body->unsupported & bit) return;
    char token[64];
    size_t length = (size_t)(row->end - row->value);
    if (length < sizeof token) {
        memcpy(token, row->value, length);
        token[length] = 0;
        char *end;
        float delta = strtof(token, &end);
        if (end == token + length && isfinite(delta) && fabsf(delta) <= ece_body_limit(row->id) / 50.f) {
            if ((body->present & bit) && body->delta[index]!=delta) {
                body->present &= (uint16_t)~bit;
                body->unsupported |= bit;
                return;
            }
            body->delta[index] = delta;
            body->present |= bit;
            return;
        }
    }
    /* Other configurations allow different ranges. Preserve their row
     * verbatim even when this build cannot map it to an in-game control. */
    body->present &= (uint16_t)~bit;
    body->unsupported |= bit;
}

/* Paired continuous type-200 controls with unique, audited default female
 * head TRI sources. Keep the visible and persisted order stable by ECE ID. */
static const uint16_t named_ids[] = {
    50,51,52,53,54,60,61,62,63,64,65,66,67,68,70,71,73,74,75,
    76,77,78,79,80,81,82,83,84,85,87,92,93,94,95,96,97,100,101,
    103,104,105,907,913,916,937,938,939,940,941,942,943,944,945,946,947,948,949,
    950,951,952,953,954,955,956,957,958,959,960,961,962,965,966,4600,4601,4602,4603,
    4604,4605,4606,4607,4608,4609,4610,4611,4612,4613,4614,4615,4616,4617,4618,4619,4620,4621,4622,
    4623,4624,4625,4626,4627,4628,4629,4630,4631,4632,4633,
};
_Static_assert(sizeof named_ids / sizeof *named_ids == ECE_NAMED_COUNT, "paired slider count");
unsigned ece_named_id(unsigned index) { return index<ECE_NAMED_COUNT ? named_ids[index] : 0; }
int ece_named_index(unsigned id) {
    unsigned lo=0,hi=ECE_NAMED_COUNT;
    while (lo<hi) {
        unsigned mid=lo+(hi-lo)/2;
        if (named_ids[mid]<id) lo=mid+1; else hi=mid;
    }
    return lo<ECE_NAMED_COUNT && named_ids[lo]==id ? (int)lo : -1;
}
static void read_named_row(EceNamedSliders *named,const QuestRow *r) {
    int i=ece_named_index((unsigned)r->id);
    if (i<0) return;
    char token[64];
    size_t n=(size_t)(r->end-r->value);
    if (!named->state[i] && n<sizeof token) {
        memcpy(token,r->value,n); token[n]=0;
        char *end;
        float value=strtof(token,&end);
        if (end==token+n && isfinite(value) && fabsf(value)<=2.0f) {
            named->value[i]=value;
            named->state[i]=1;
            return;
        }
    }
    named->value[i]=0;
    named->state[i]=2;
}

EceVertexStatus ece_quest_face_read(const char *data, size_t length, EceQuestFace *out) {
    if (length > ECE_QUEST_FACE_LIMIT) return ECE_VERTEX_TOO_LARGE;
    if (!data || !out || length <= sizeof wire - 1 || memcmp(data, wire, sizeof wire - 1))
        return ECE_VERTEX_UNSUPPORTED;
    /* Select the vertex rows for the existing exact packed-integer parser.
     * Other numeric values may use ActionScript scientific notation. */
    char *slot = malloc(sizeof header + length);
    if (!slot) return ECE_VERTEX_SHORT_BUFFER;
    memcpy(slot, header, sizeof header - 1);
    size_t used = sizeof header - 1;
    EceQuestFace result = {0};
    EceVertexStatus status = ECE_VERTEX_MALFORMED;
    const char *s = data + sizeof wire - 1, *end = data + length;
    while (s < end) {
        QuestRow r;
        if (!row(&s, end, &r)) goto done;
        if (r.id == 800 || r.id == -800 || r.id <= -10000) {
            size_t n = (size_t)(r.end - r.begin - 1);
            memcpy(slot + used, r.begin + 1, n);
            used += n;
            slot[used++] = '\n';
        } else if (r.id == -46) {
            /* The original quest treats the value as a Papyrus Int and
             * masks to RGB. Packed ARGB may be spelled signed or unsigned. */
            bool negative = *r.value=='-';
            uint32_t raw;
            if (result.has_hair || !unsigned_number(r.value+negative,r.end,
                    negative ? UINT32_C(2147483648) : UINT32_MAX,&raw)) goto done;
            result.hair_rgb=(negative ? 0u-raw : raw) & 0xffffffu;
            result.has_hair = true;
        } else if (ece_body_limit((unsigned)r.id)) {
            read_body_row(&result.body, &r);
        } else if (r.id == 99998) {
            if (s != end || r.end - r.value != 1 || *r.value != '0') goto done;
            result.limited_menu = true;
            result.named.limited = true;
        } else read_named_row(&result.named,&r);
    }
    if (used != sizeof header - 1) {
        status = ece_slot_vertices(slot, used, &result.vertices);
        if (status != ECE_VERTEX_OK) goto done;
    } else result.vertices.version_two = true;
    *out = result;
    status = ECE_VERTEX_OK;
done:
    free(slot);
    return status;
}

/* Preserve all other quest bytes, including the terminal limited-menu marker
 * and unrecognized sliders. Existing formatting preceding the value survives. */
static EceVertexStatus replace_value(const char *data, size_t length, int id, const char *value,
                                    char **output, size_t *output_length) {
    const char *end=data+length,*s=data+sizeof wire-1,*last=data,*marker=end;
    size_t size=0, n=strlen(value);
    char *copy=malloc(ECE_QUEST_FACE_LIMIT+1);
    if (!copy) return ECE_VERTEX_SHORT_BUFFER;
    bool found=false;
    while (s<end) {
        QuestRow r;
        if (!row(&s,end,&r)) { free(copy); return ECE_VERTEX_MALFORMED; }
        if (r.id==99998) marker=r.begin;
        if (r.id!=id) continue;
        /* An ECE ID may be shown in multiple menu categories. Preserve
         * their order and spacing, updating all equivalent occurrences. */
        size_t raw=(size_t)(r.value-last);
        if (raw>ECE_QUEST_FACE_LIMIT-size || n>ECE_QUEST_FACE_LIMIT-size-raw) goto too_large;
        memcpy(copy+size,last,raw); size+=raw;
        memcpy(copy+size,value,n); size+=n;
        last=r.end;
        found=true;
    }
    if (!found) {
        char prefix[20];
        int count=snprintf(prefix,sizeof prefix,",%d,",id);
        size_t raw=(size_t)(marker-last);
        if (count<0 || (size_t)count>=sizeof prefix || raw+(size_t)count+n>ECE_QUEST_FACE_LIMIT-size)
            goto too_large;
        memcpy(copy+size,last,raw); size+=raw;
        memcpy(copy+size,prefix,(size_t)count); size+=(size_t)count;
        memcpy(copy+size,value,n); size+=n;
        last=marker;
    }
    size_t tail=(size_t)(end-last);
    if (tail>ECE_QUEST_FACE_LIMIT-size) goto too_large;
    memcpy(copy+size,last,tail); size+=tail;
    copy[size]=0;
    *output=copy; *output_length=size;
    return ECE_VERTEX_OK;
too_large:
    free(copy);
    return ECE_VERTEX_TOO_LARGE;
}

EceVertexStatus ece_quest_face_replace_hair(const char *data, size_t length, uint32_t rgb,
                                           char **output, size_t *output_length) {
    if (rgb > 0xffffff || !output || !output_length) return ECE_VERTEX_MALFORMED;
    EceQuestFace old;
    EceVertexStatus status = ece_quest_face_read(data, length, &old);
    if (status != ECE_VERTEX_OK) return status;
    char value[12];
    snprintf(value, sizeof value, "%u", (unsigned)rgb);
    return replace_value(data, length, -46, value, output, output_length);
}

EceVertexStatus ece_quest_face_replace_body(const char *data, size_t length, unsigned id, int hundredths,
                                           char **output, size_t *output_length) {
    return ece_quest_face_replace_body_scaled(data,length,id,hundredths,1,output,output_length);
}
EceVertexStatus ece_quest_face_replace_body_scaled(const char *data,size_t length,unsigned id,int hundredths,
                                                  unsigned factor,char **output,size_t *output_length) {
    if (factor!=1 && factor!=2) return ECE_VERTEX_MALFORMED;
    int limit = ece_body_limit(id)*(int)factor;
    if (!limit || hundredths < -limit || hundredths > limit || !output || !output_length)
        return ECE_VERTEX_MALFORMED;
    EceQuestFace old;
    EceVertexStatus status = ece_quest_face_read(data, length, &old);
    if (status != ECE_VERTEX_OK) return status;
    int extra=ece_body_extra_index(id);
    if (extra>=0 ? old.body.extra.state[extra]==2 : (old.body.unsupported & (1u << (id - ECE_BODY_FIRST_ID)))) return ECE_VERTEX_UNSUPPORTED;
    unsigned mag = (unsigned)abs(hundredths);
    char value[16];
    snprintf(value, sizeof value, "%s%u.%02u", hundredths < 0 ? "-" : "", mag / 100, mag % 100);
    return replace_value(data, length, (int)id, value, output, output_length);
}

EceVertexStatus ece_quest_face_replace_named(const char *data,size_t length,unsigned id,int hundredths,
                                            char **output,size_t *output_length) {
    return ece_quest_face_replace_named_scaled(data,length,id,hundredths,1,output,output_length);
}
EceVertexStatus ece_quest_face_replace_named_scaled(const char *data,size_t length,unsigned id,int hundredths,
                                                   unsigned factor,char **output,size_t *output_length) {
    if(factor!=1 && factor!=2) return ECE_VERTEX_MALFORMED;
    int i=ece_named_index(id);
    if (i<0 || hundredths < -100*(int)factor || hundredths > 100*(int)factor || !output || !output_length) return ECE_VERTEX_MALFORMED;
    EceQuestFace face;
    EceVertexStatus status=ece_quest_face_read(data,length,&face);
    if (status!=ECE_VERTEX_OK) return status;
    if ((face.limited_menu && (hundredths < -100 || hundredths > 100)) ||
        face.named.state[i]==2 || fabsf(face.named.value[i])>(face.limited_menu ? 1.f : (float)factor)) return ECE_VERTEX_UNSUPPORTED;
    unsigned mag=(unsigned)abs(hundredths);
    char text[16];
    snprintf(text,sizeof text,"%s%u.%02u",hundredths<0?"-":"",mag/100,mag%100);
    return replace_value(data,length,(int)id,text,output,output_length);
}

EceVertexStatus ece_quest_face_replace_vertices(const char *data, size_t length,
                                               const EceSlotVertices *replacement,
                                               char **output, size_t *output_length) {
    if (!replacement || !output || !output_length) return ECE_VERTEX_MALFORMED;
    EceQuestFace old;
    EceVertexStatus status = ece_quest_face_read(data, length, &old);
    if (status != ECE_VERTEX_OK) return status;
    if (!replacement->version_two ||
        (replacement->vertex_num != ECE_VERTEX_MODEL_FEMALE && replacement->vertex_num != ECE_VERTEX_MODEL_MALE) ||
        (old.vertices.vertex_num && replacement->vertex_num != old.vertices.vertex_num))
        return ECE_VERTEX_MODEL_MISMATCH;
    char *copy = malloc(ECE_QUEST_FACE_LIMIT + 1);
    if (!copy) return ECE_VERTEX_SHORT_BUFFER;
    memcpy(copy, wire, sizeof wire - 1);
    size_t used = sizeof wire - 1;
    const char *s = data + used, *end = data + length, *marker = end;
    while (s < end) {
        QuestRow r;
        if (!row(&s, end, &r)) { free(copy); return ECE_VERTEX_MALFORMED; }
        if (r.id == 99998) marker = r.begin;
        else if (r.id > -10000) {
            size_t n = (size_t)(r.end - r.begin);
            memcpy(copy + used, r.begin, n);
            used += n;
        }
    }
    if (!old.vertices.vertex_num) {
        int n = snprintf(copy + used, ECE_QUEST_FACE_LIMIT + 1 - used, ",800,0,-800,%u",
                         (unsigned)replacement->vertex_num);
        if (n < 0 || (size_t)n > ECE_QUEST_FACE_LIMIT - used) { free(copy); return ECE_VERTEX_TOO_LARGE; }
        used += (size_t)n;
    }
    unsigned editable = replacement->vertex_num == ECE_VERTEX_MODEL_FEMALE ? ECE_VERTEX_FEMALE_EDITABLE : ECE_VERTEX_IDS;
    for (unsigned i = 0; i < ECE_VERTEX_IDS; ++i) {
        const EceVertexOffset v = replacement->offset[i];
        if (!v.present) continue;
        if (i >= editable || v.x < -127 || v.y < -127 || v.z < -127) { free(copy); return ECE_VERTEX_MALFORMED; }
        unsigned packed = ((unsigned)(v.x + 127) << 16) | ((unsigned)(v.y + 127) << 8) | (unsigned)(v.z + 127);
        int n = snprintf(copy + used, ECE_QUEST_FACE_LIMIT + 1 - used, ",-%u,%u", 10000 + i, packed);
        if (n < 0 || (size_t)n > ECE_QUEST_FACE_LIMIT - used) { free(copy); return ECE_VERTEX_TOO_LARGE; }
        used += (size_t)n;
    }
    size_t tail = (size_t)(end - marker);
    if (tail > ECE_QUEST_FACE_LIMIT - used) { free(copy); return ECE_VERTEX_TOO_LARGE; }
    memcpy(copy + used, marker, tail);
    used += tail;
    copy[used] = '\0';
    *output = copy;
    *output_length = used;
    return ECE_VERTEX_OK;
}
