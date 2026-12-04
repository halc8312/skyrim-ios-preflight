/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_extra_preview.h"
#include "ece_tri_file.h"

#include <float.h>
#include <math.h>
#include <stdbool.h>
#include <string.h>

_Static_assert(sizeof(float) == 4 && sizeof(double) == 8, "ECE TRI and preview precision");

static unsigned char fold(unsigned char c) {
    return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}

static bool equal(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && fold((unsigned char)*a) == fold((unsigned char)*b)) { ++a; ++b; }
    return *a == *b;
}

static char *field(char **line, int separator) {
    char *start = *line;
    if (!start) return NULL;
    char *end = strchr(start, separator);
    *line = end ? end + 1 : NULL;
    if (!end) end = start + strlen(start);
    while (start < end && (*start == ' ' || *start == '\t')) ++start;
    while (end > start && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r')) --end;
    *end = 0;
    return start;
}

static bool number(const char *s, unsigned *out) {
    if (!s || !*s) return false;
    unsigned n = 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9' || (n = 10 * n + (unsigned)(*s - '0')) > 65535) return false;
    }
    *out = n;
    return true;
}

static bool identifier(const char *name, const char *prefix) {
    if (!name || strlen(name) >= ECE_EXTRA_NAME || strncmp(name, prefix, strlen(prefix))) return false;
    name += strlen(prefix);
    if (!*name) return false;
    for (; *name; ++name) {
        unsigned char c = fold((unsigned char)*name);
        if (!(c == '_' || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return false;
    }
    return true;
}

typedef struct {
    const char *label, *left, *right;
    unsigned source[2];
} SourceRule;

/* The paired names still come from the independently verified INI. */
static const SourceRule rules[] = {
    [ECE_HUMAN_CME]     = {"$CME_",  "CME_",  "CME_",  {ECE_EXTRA_CME,  ECE_EXTRA_CME}},
    [ECE_HUMAN_ECE]     = {"$ECE_",  "ece_",  "ece_",  {ECE_EXTRA_ECE,  ECE_EXTRA_ECE}},
    [ECE_HUMAN_RANS]    = {"$RANs_", "RANs_", "RANs_", {ECE_EXTRA_RANS, ECE_EXTRA_RANS}},
    [ECE_HUMAN_ECE_CME] = {"$CME_",  "ece_",  "CME_",  {ECE_EXTRA_ECE,  ECE_EXTRA_CME}},
};

static EceExtraStatus settings(EceExtraBytes ini, unsigned id, EceHumanGroup group, bool female, EceExtraInfo *out) {
    static const char *const female_files[ECE_EXTRA_SOURCES] = {
        "Data/Meshes/actors/character/character assets/femaleheadchargen.tri",
        "baseHeadFemale.tri", "CME_HeadFemale.tri", "ECEHeadFemale.tri", "RANs_HeadFemale.tri", "femalehead.tri"
    };
    static const char *const male_files[ECE_EXTRA_SOURCES]={
        "Data/Meshes/actors/character/character assets/maleheadcustomizations.tri",
        "baseHeadMale.tri","CME_HeadMale.tri","ECE_HeadMale.tri","RANs_HeadMale.tri","malehead.tri"
    };
    const char *const *files=female ? female_files:male_files;
    if (memchr(ini.bytes, 0, ini.length)) return ECE_EXTRA_MALFORMED;
    bool head = false, slider = false;
    EceExtraStatus result = ECE_EXTRA_OK;
    const uint8_t *p = ini.bytes, *end = p + ini.length;
    if (ini.length >= 3 && !memcmp(p, "\xEF\xBB\xBF", 3)) p += 3;
    while (p < end) {
        const uint8_t *nl = memchr(p, '\n', (size_t)(end - p));
        size_t n = (size_t)((nl ? nl : end) - p);
        char buf[1025];
        if (n >= sizeof buf) return ECE_EXTRA_LIMIT;
        memcpy(buf, p, n); buf[n] = 0;
        p = nl ? nl + 1 : end;
        char *line = buf;
        while (*line == ' ' || *line == '\t') ++line;
        if (!*line || *line == '#' || *line == ';' || *line == '[') continue;
        /* Untranslated expression labels also occupy numeric IDs. */
        if (*line != '-' && *line != '$' && (strchr(line, '=') || !strchr(line, ','))) {
            if (!equal(field(&line, '='), female?"Files":"mFiles")) continue;
            char *target = field(&line, ',');
            if (!target || !*target) return ECE_EXTRA_MALFORMED;
            for (char *c = target; *c; ++c) if (*c == '\\') *c = '/';
            if (!equal(target, files[0])) continue;
            if (head) return ECE_EXTRA_AMBIGUOUS;
            head = true;
            for (unsigned i = 1; i < ECE_EXTRA_SOURCES; ++i) {
                const char *name = field(&line, ',');
                if (!name || !*name) return ECE_EXTRA_NO_SOURCE;
                if (!equal(name, files[i])) return ECE_EXTRA_UNSUPPORTED;
            }
            if (line) return ECE_EXTRA_UNSUPPORTED;
            continue;
        }
        char *label = field(&line, ',');
        unsigned key;
        if (!number(field(&line, ','), &key)) return ECE_EXTRA_MALFORMED;
        if (key != id) continue;
        if (slider) return ECE_EXTRA_AMBIGUOUS;
        slider = true;
        char *type = field(&line, ',');
        char *left = field(&line, ',');
        char *right = field(&line, ',');
        const SourceRule *rule = &rules[group];
        const char *prefix = (id == 105 && group == ECE_HUMAN_ECE) ? "$CME_" : rule->label;
        if (!equal(type, "200") || line || !identifier(label, prefix) ||
            !identifier(left, rule->left) || !identifier(right, rule->right)) {
            result = ECE_EXTRA_UNSUPPORTED;
            continue;
        }
        if (equal(left, right)) return ECE_EXTRA_AMBIGUOUS;
        memcpy(out->label, label, strlen(label) + 1);
        memcpy(out->left, left, strlen(left) + 1);
        memcpy(out->right, right, strlen(right) + 1);
    }
    if (!head) return ECE_EXTRA_NO_SOURCE;
    return slider ? result : ECE_EXTRA_NO_SLIDER;
}

typedef struct {
    const uint8_t *base, *triangles;
    uint32_t vertices, faces, uv;
} Shape;

typedef struct {
    const uint8_t *triples;
    float scale;
    unsigned source, record;
} Side;

typedef struct {
    EceExtraInfo def;
    Side side[2];
    unsigned id;
    EceHumanGroup group;
    double coefficient;
} Pair;

static EceExtraStatus scan(EceExtraBytes file, unsigned source, Shape *head, Pair *pairs, size_t pairs_count) {
    EceTriFile tri;
    EceTriStatus status = ece_tri_open(file.bytes, file.length, &tri);
    if (status == ECE_TRI_LIMIT) return ECE_EXTRA_LIMIT;
    if (status == ECE_TRI_UNSUPPORTED) return ECE_EXTRA_UNSUPPORTED;
    if (status != ECE_TRI_OK) return ECE_EXTRA_MALFORMED;
    if (source == ECE_EXTRA_CHARGEN) *head = (Shape){tri.base, tri.triangles, tri.vertices, tri.faces, tri.uv};
    if (head->vertices != tri.vertices || head->faces != tri.faces || head->uv != tri.uv ||
        memcmp(head->triangles, tri.triangles, tri.faces * 12)) return ECE_EXTRA_MESH;
    /* Unused add-ons can have different base positions or UV layouts.
     * Require the whole geometry block to agree on the two used sources. */
    if ((source == ECE_EXTRA_BASE || source == ECE_EXTRA_CME) &&
        memcmp(head->base, tri.base, tri.offset - 64)) return ECE_EXTRA_MESH;
    for (unsigned i = 0; i < tri.records; ++i) {
        EceTriRecord record;
        if (ece_tri_next(&tri, &record) != ECE_TRI_OK) return ECE_EXTRA_MALFORMED;
        bool used = false;
        for (size_t k = 0; k < pairs_count; ++k) {
            Pair *pair = &pairs[k];
            int which = equal(record.name, pair->def.left) ? 0 : equal(record.name, pair->def.right) ? 1 : -1;
            if (which < 0) continue;
            if (used || pair->side[which].triples) return ECE_EXTRA_AMBIGUOUS;
            used = true;
            pair->side[which] = (Side){record.triples, record.scale, source, i};
        }
    }
    return ECE_EXTRA_OK;
}

static bool overlap(const void *a, size_t na, const void *b, size_t nb) {
    uintptr_t x = (uintptr_t)a, y = (uintptr_t)b;
    return x <= y ? y - x < na : x - y < nb;
}

static double distance2(const uint8_t *a, const uint8_t *b) {
    double sum = 0;
    for (unsigned j = 0; j < 3; ++j) {
        double delta = (double)ece_tri_float(a + 4*j) - ece_tri_float(b + 4*j);
        sum += delta * delta;
    }
    return sum;
}

/* scan() already checked all indices and the full ordered triangle list
 * against the standard head. Every vertex, including coincident seam
 * vertices, must have an identified position in that list. */
static bool projected_geometry(const EceExtraInput *input, Shape head) {
    const uint8_t *other = input->head[ECE_EXTRA_ECE].bytes + 64;
    size_t geometry = 12*head.vertices + 24*head.faces + 8*head.uv;
    if (memcmp(other, input->head[ECE_EXTRA_RANS].bytes + 64, geometry)) return false;
    bool used[ECE_EXTRA_VERTICES] = {false};
    for (unsigned i = 0; i < head.faces; ++i) {
        const uint8_t *p = head.triangles + 12*i;
        unsigned a = ece_tri_u32(p), b = ece_tri_u32(p+4), c = ece_tri_u32(p+8);
        if (!distance2(head.base + 12*a, head.base + 12*b) ||
            !distance2(head.base + 12*b, head.base + 12*c) ||
            !distance2(head.base + 12*c, head.base + 12*a)) return false;
        used[a] = used[b] = used[c] = true;
    }
    double radius2 = 0;
    for (unsigned i = 0; i < head.vertices; ++i) {
        if (!used[i]) return false;
        double d = distance2(head.base + 12*i, other + 12*i);
        if (d > radius2) radius2 = d;
    }
    if (!radius2) return true;
    /* Require the greatest same-index drift to be less than half the
     * distance between any two distinct base points. By triangle
     * inequality, nearest correspondence then holds both ways. Ties
     * are allowed only for points coincident in BOTH meshes. */
    for (unsigned i = 0; i < head.vertices; ++i) {
        for (unsigned j = 0; j < i; ++j) {
            double gap = distance2(head.base + 12*i, head.base + 12*j);
            if (gap > 4*radius2) continue;
            if (gap || distance2(other + 12*i, other + 12*j)) return false;
        }
    }
    return true;
}

static EceExtraStatus resolve(const EceExtraInput *input, Pair *pairs, size_t count, Shape *head) {
    if (!input->ini.bytes || !input->ini.length) return ECE_EXTRA_NO_SOURCE;
    if (input->ini.length > ECE_EXTRA_INI_LIMIT) return ECE_EXTRA_LIMIT;
    for (size_t k = 0; k < count; ++k) {
        EceExtraStatus status = settings(input->ini, pairs[k].id, pairs[k].group, true, &pairs[k].def);
        if (status) return status;
        for (size_t j = 0; j < k; ++j)
            if (equal(pairs[k].def.label, pairs[j].def.label)) return ECE_EXTRA_AMBIGUOUS;
    }
    for (unsigned s = 0; s < ECE_EXTRA_SOURCES; ++s) {
        EceExtraBytes file = input->head[s];
        if (!file.bytes || !file.length) return ECE_EXTRA_NO_SOURCE;
        if (file.length > ECE_EXTRA_TRI_LIMIT) return ECE_EXTRA_LIMIT;
        EceExtraStatus error = scan(file, s, head, pairs, count);
        if (error) return error;
    }
    bool projection = false;
    for (size_t k = 0; k < count; ++k) {
        const Side *sides = pairs[k].side;
        if (!sides[0].triples || !sides[1].triples) return ECE_EXTRA_NO_PAIR;
        const SourceRule *rule = &rules[pairs[k].group];
        if (sides[0].source != rule->source[0] || sides[1].source != rule->source[1])
            return ECE_EXTRA_UNSUPPORTED;
        projection |= pairs[k].group != ECE_HUMAN_CME;
        pairs[k].def.vertices = (uint16_t)head->vertices;
        pairs[k].def.left_record = (uint16_t)sides[0].record;
        pairs[k].def.right_record = (uint16_t)sides[1].record;
    }
    if (projection && !projected_geometry(input, *head)) return ECE_EXTRA_MESH;
    return ECE_EXTRA_OK;
}

static EceExtraStatus check_outputs(const EceExtraInput *input, double *xyz, size_t bytes,
                                    void *info, size_t info_size) {
    if (overlap(xyz, bytes, info, info_size) || overlap(xyz, bytes, input, sizeof *input) ||
        overlap(info, info_size, input, sizeof *input)) return ECE_EXTRA_INVALID;
    for (unsigned k = 0; k <= ECE_EXTRA_SOURCES; ++k) {
        EceExtraBytes src = k == ECE_EXTRA_SOURCES ? input->ini : input->head[k];
        if (overlap(xyz, bytes, src.bytes, src.length) || overlap(info, info_size, src.bytes, src.length))
            return ECE_EXTRA_INVALID;
    }
    return ECE_EXTRA_OK;
}

static EceExtraStatus gather_named_records(const EceExtraInput *input,unsigned sources,unsigned vertices,
                                          Pair *pairs,unsigned count,const unsigned *admitted,EceNamedPair *out) {
    unsigned unknown[ECE_EXTRA_NAMED_MAX]={0};
    EceTriFile head={0};
    for (unsigned source=0;source<sources;++source) {
        EceExtraBytes file=input->head[source];
        EceTriFile tri;
        if (!file.bytes || file.length>ECE_EXTRA_TRI_LIMIT ||
            ece_tri_open_source(file.bytes,file.length,&tri)!=ECE_TRI_OK) return ECE_EXTRA_MALFORMED;
        if (!source) {
            if (tri.vertices!=vertices) return ECE_EXTRA_MESH;
            head=tri;
        }
        bool topology=tri.vertices==vertices && head.vertices==vertices && tri.faces==head.faces &&
            !memcmp(tri.triangles,head.triangles,12u*tri.faces);
        for (unsigned j=0;j<tri.records;++j) {
            EceTriRecord record;
            if (ece_tri_next_source(&tri,&record)!=ECE_TRI_OK) return ECE_EXTRA_MALFORMED;
            for (unsigned i=0;i<count;++i) {
                if (!admitted[i]) continue;
                Pair *p=&pairs[i];
                int side=equal(record.name,p->def.left)?0:equal(record.name,p->def.right)?1:-1;
                if (side<0 || !(admitted[i] & (1u<<side))) continue;
                if (!topology || p->side[side].triples) {
                    unknown[i] |= 1u << side;
                    continue;
                }
                p->side[side]=(Side){record.triples,record.scale,source,j};
            }
        }
    }
    for (unsigned i=0;i<count;++i) {
        Pair *p=&pairs[i];
        out[i]=(EceNamedPair){.id=p->id};
        memcpy(out[i].label,p->def.label,sizeof out[i].label);
        if (!admitted[i]) continue;
        out[i].known_sides = admitted[i] & ~unknown[i];
        for (unsigned j=0;j<2;++j) {
            if (!(out[i].known_sides & (1u << j))) continue;
            out[i].triples[j]=p->side[j].triples;
            out[i].scale[j]=p->side[j].scale;
        }
    }
    return ECE_EXTRA_OK;
}

/* Read every configured source, including the expression mesh. A shared
 * record name is ambiguous even when the other source uses a different
 * topology. Only the actual source of a selected displacement must share
 * the observed head's full, ordered triangle index stream. */
EceExtraStatus ece_extra_named_part_bank(const EceExtraInput *input, unsigned sources, bool female,
                                        unsigned vertices, EceNamedPair out[ECE_HUMAN_PAIRS]) {
    if (!input || !out || (!vertices || vertices>ECE_EXTRA_VERTICES || !sources || sources>ECE_EXTRA_SOURCES) || !input->ini.bytes ||
        !input->ini.length || input->ini.length>ECE_EXTRA_INI_LIMIT) return ECE_EXTRA_INVALID;
    Pair pairs[ECE_HUMAN_PAIRS]={0};
    unsigned count=0;
    unsigned admitted[ECE_HUMAN_PAIRS]={0};
    for (unsigned id=0;id<=4633;++id) {
        EceHumanGroup group=ece_extra_human_group((int)id);
        if (group>=ECE_HUMAN_STOCK) continue;
        if (count==ECE_HUMAN_PAIRS) return ECE_EXTRA_LIMIT;
        Pair *p=&pairs[count];
        p->id=id; p->group=group;
        admitted[count++]=settings(input->ini,id,group,female,&p->def)==ECE_EXTRA_OK ? 3u : 0u;
    }
    if (count!=ECE_HUMAN_PAIRS) return ECE_EXTRA_NO_PAIR;
    return gather_named_records(input,sources,vertices,pairs,count,admitted,out);
}

/* INI slider types 0/100/200 select female/male/both. The low two digits
 * independently describe the operation (0 = continuous TRI morph). The
 * profile verifier pins the INI and exactly the paths assigned to this part. */
EceExtraStatus ece_extra_full_part_bank(const EceExtraInput *input,unsigned sources,bool female,unsigned vertices,
                                       const unsigned *ids,unsigned count,EceNamedPair *out) {
    if (!input || !out || !ids || !count || count>ECE_EXTRA_NAMED_MAX ||
        !sources || sources>ECE_EXTRA_SOURCES || !vertices || vertices>ECE_EXTRA_VERTICES ||
        !input->ini.bytes || !input->ini.length || input->ini.length>ECE_EXTRA_INI_LIMIT)
        return ECE_EXTRA_INVALID;
    if (memchr(input->ini.bytes,0,input->ini.length)) return ECE_EXTRA_MALFORMED;
    Pair pairs[ECE_EXTRA_NAMED_MAX]={0};
    unsigned admitted[ECE_EXTRA_NAMED_MAX]={0},family[ECE_EXTRA_NAMED_MAX]={0};
    for (unsigned i=0;i<count;++i) {
        if (!ids[i] || (i && ids[i]<=ids[i-1])) return ECE_EXTRA_INVALID;
        pairs[i].id=ids[i];
    }
    const uint8_t *p=input->ini.bytes,*end=p+input->ini.length;
    if (end-p>=3 && !memcmp(p,"\xEF\xBB\xBF",3)) p+=3;
    while (p<end) {
        const uint8_t *nl=memchr(p,'\n',(size_t)(end-p));
        size_t n=(size_t)((nl ? nl : end)-p);
        char scratch[1025];
        if (n>=sizeof scratch) return ECE_EXTRA_LIMIT;
        memcpy(scratch,p,n); scratch[n]=0;
        p=nl ? nl+1 : end;
        char *line=scratch;
        char *label=field(&line,',');
        unsigned id,type;
        if (!*label || *label=='#' || *label==';' || *label=='[' || strchr(label,'=') ||
            !number(field(&line,','),&id) || !number(field(&line,','),&type)) continue;
        if (type!=200 && type!=(female ? 0u : 100u)) continue;
        unsigned i=0;
        while (i<count && ids[i]<id) ++i;
        if (i==count || ids[i]!=id) continue;
        char *side[2]={0};
        side[0]=field(&line,',');
        side[1]=field(&line,',');
        if (strlen(label)>=ECE_EXTRA_NAME || !identifier(side[0],"") || !identifier(side[1],"") ||
            line || equal(side[0],side[1])) return ECE_EXTRA_MALFORMED;
        EceExtraInfo *def=&pairs[i].def;
        if (!*def->label) {
            strcpy(def->label,label);
            strcpy(def->left,side[0]);
            strcpy(def->right,side[1]);
            admitted[i]=3;
            family[i]=type;
        } else {
            /* LE 1.59 merges the later category bit into the first descriptor
             * of the same ID, sex mask and label. The later descriptor is
             * marked type 99 and skipped by signed-morph lookup. */
            if (family[i]!=type || strcmp(def->label,label)) return ECE_EXTRA_AMBIGUOUS;
        }
    }
    /* NoMorph explicitly denotes the zero vector, even if a different
     * source includes a record with that spelling. */
    for (unsigned i=0;i<count;++i) {
        if (equal(pairs[i].def.left,"NoMorph")) pairs[i].def.left[0]=0;
        if (equal(pairs[i].def.right,"NoMorph")) pairs[i].def.right[0]=0;
    }
    return gather_named_records(input,sources,vertices,pairs,count,admitted,out);
}

EceExtraStatus ece_extra_named_bank(const EceExtraInput *input,unsigned vertices,EceNamedPair out[ECE_HUMAN_PAIRS]) {
    if (vertices!=996 && vertices!=898) return ECE_EXTRA_INVALID;
    EceExtraStatus status=ece_extra_named_part_bank(input,ECE_EXTRA_SOURCES,vertices==996,vertices,out);
    if (status!=ECE_EXTRA_OK) return status;
    unsigned complete=0;
    for (unsigned i=0;i<ECE_HUMAN_PAIRS;++i) {
        if (out[i].known_sides==3 && out[i].triples[0] && out[i].triples[1]) ++complete;
        else out[i].triples[0]=out[i].triples[1]=NULL;
    }
    return complete ? ECE_EXTRA_OK : ECE_EXTRA_NO_PAIR;
}

static EceExtraStatus compose(Shape head, const Pair *pairs, size_t count, double *xyz, uint16_t *moved_count) {
    double next[3 * ECE_EXTRA_VERTICES] = {0};
    for (size_t k = 0; k < count; ++k) {
        const double value = pairs[k].coefficient;
        const Side *s = &pairs[k].side[value < 0 ? 0 : 1];
        const double weight = (double)s->scale * fabs(value);
        for (unsigned j = 0; j < 3*head.vertices; ++j)
            next[j] += weight * ece_tri_i16(s->triples + 2*j);
    }
    for (unsigned i = 0; i < head.vertices; ++i) {
        bool moved = false;
        for (unsigned j = 3*i; j < 3*i+3; ++j) {
            const double src = ece_tri_float(head.base + 4*j);
            next[j] = next[j] ? src + next[j] : src;
            if (!isfinite(next[j]) || fabs(next[j]) > FLT_MAX) return ECE_EXTRA_MALFORMED;
            moved |= next[j] != src;
        }
        *moved_count += moved;
    }
    memcpy(xyz, next, 3*head.vertices * sizeof *xyz);
    return ECE_EXTRA_OK;
}

EceExtraStatus ece_extra_head_preview(const EceExtraInput *input, unsigned id, double coefficient,
                                      double *xyz, size_t xyz_count, EceExtraInfo *info) {
    if (!input || !info || !xyz || !isfinite(coefficient) || fabs(coefficient) > 1.0 ||
        id < 44 || id > 65535) return ECE_EXTRA_INVALID;
    Pair pair = {.id = id, .coefficient = coefficient};
    Shape head = {0};
    EceExtraStatus error = resolve(input, &pair, 1, &head);
    if (error) return error;
    if (xyz_count < 3*head.vertices) return ECE_EXTRA_LIMIT;
    error = check_outputs(input, xyz, 3*head.vertices * sizeof *xyz, info, sizeof *info);
    if (!error) error = compose(head, &pair, 1, xyz, &pair.def.moved);
    if (!error) *info = pair.def;
    return error;
}

const uint16_t ece_extra_covered[ECE_EXTRA_COVERED] = {
    51, 52, 53, 60, 61, 62, 63, 64, 70, 71, 73, 74, 75, 76, 77,
    78, 79, 80, 81, 82, 83, 84, 85, 87, 92, 94, 95, 96, 97
};

static bool covered(unsigned id) {
    for (unsigned i = 0; i < ECE_EXTRA_COVERED; ++i)
        if (ece_extra_covered[i] == id) return true;
    return false;
}

EceHumanGroup ece_extra_human_group(int id) {
    if (id < 0) return ECE_HUMAN_NEGATIVE;
    if (covered((unsigned)id)) return ECE_HUMAN_CME;
    if (id == 54) return ECE_HUMAN_ECE_CME;
    if (id == 100 || id == 101 || (id >= 103 && id <= 105)) return ECE_HUMAN_ECE;
    if (id == 50 || id == 4626 || (id >= 937 && id <= 961) || id == 965 || id == 966)
        return ECE_HUMAN_ONE_SIDED;
    if ((id >= 65 && id <= 68) || id == 962) return ECE_HUMAN_ABSENT;
    switch (id) {
        case 11: case 20: case 22: case 25: case 26: case 31: case 32:
        case 33: case 38: case 44: case 903: case 905: case 907: case 4607:
            return ECE_HUMAN_DUPLICATE;
    }
    if (id >= 4600 && id <= 4633) return ECE_HUMAN_RANS;
    if ((id >= 12 && id <= 18) || (id >= 28 && id <= 30) || (id >= 35 && id <= 43))
        return ECE_HUMAN_STOCK;
    if ((id >= 1 && id <= 46) || id == 93 || id == 99 || id == 102 || id == 800 ||
        (id >= 901 && id <= 916) || (id >= 927 && id <= 936) || id == 1342) return ECE_HUMAN_OTHER_TYPE;
    return ECE_HUMAN_UNKNOWN;
}

/* Fixed ASCII decimal with at most nine places. For coefficients, both
 * integers are exact in binary64, leaving one rounding at division.
 * Negative IDs can carry packed 32-bit values. Only zero vs nonzero
 * matters for those rows. Their numerator still fits in uint64_t. */
static bool decimal(const char *s, bool packed, double *v) {
    if (!s || strlen(s) > 32) return false;
    bool negative = *s == '-';
    if (negative || *s == '+') ++s;
    if (*s < '0' || *s > '9') return false;
    const uint64_t limit = packed ? UINT32_MAX : 1000000u;
    uint64_t n = 0, denominator = 1;
    while (*s >= '0' && *s <= '9') {
        n = 10*n + (unsigned)(*s++ - '0');
        if (n > limit) return false;
    }
    if (*s == '.') {
        ++s;
        if (*s < '0' || *s > '9') return false;
        while (*s >= '0' && *s <= '9') {
            if (denominator == 1000000000) return false;
            denominator *= 10;
            n = 10*n + (unsigned)(*s++ - '0');
        }
    }
    if (*s || n > limit * denominator) return false;
    *v = (negative ? -(double)n : (double)n) / (double)denominator;
    return true;
}

/* Reject unknown version declarations even when the capitalization or
 * spacing would otherwise let them look like arbitrary comments. */
static bool version_line(const char *line) {
    if (*line++ != '#') return false;
    while (*line == ' ' || *line == '\t') ++line;
    for (const char *s = "version"; *s; ++s, ++line)
        if (fold((unsigned char)*line) != (unsigned char)*s) return false;
    return true;
}

static EceExtraStatus coefficients(EceExtraBytes slot, Pair *pairs, size_t count,
                                   bool human, EceHumanSummary *result) {
    EceExtraSummary *info = &result->total;
    if (memchr(slot.bytes, 0, slot.length)) return ECE_EXTRA_MALFORMED;
    const uint8_t *p = slot.bytes, *end = p + slot.length;
    if (slot.length >= 3 && !memcmp(p, "\xEF\xBB\xBF", 3)) p += 3;
    bool header = false, rows = false, v2 = false;
    /* Signed IDs of magnitude <=65535. Negative rows can encode vertex
     * edits: count them as unsupported without reinterpreting the sign. */
    uint8_t seen[16384] = {0};
    unsigned total = 0;
    while (p < end) {
        const uint8_t *nl = memchr(p, '\n', (size_t)(end - p));
        size_t n = (size_t)((nl ? nl : end) - p);
        char buf[1025];
        if (n >= sizeof buf) return ECE_EXTRA_LIMIT;
        memcpy(buf, p, n); buf[n] = 0;
        p = nl ? nl + 1 : end;
        while (n && (buf[n-1] == ' ' || buf[n-1] == '\t' || buf[n-1] == '\r')) buf[--n] = 0;
        char *line = buf;
        while (*line == ' ' || *line == '\t') ++line;
        if (!*line) continue;
        if (!strcmp(line, "# CharacterMakingExtender face data")) {
            if (header) return ECE_EXTRA_AMBIGUOUS;
            header = true;
        } else if (!header) return ECE_EXTRA_MALFORMED;
        else if (version_line(line)) {
            if (v2) return ECE_EXTRA_AMBIGUOUS;
            if (rows) return ECE_EXTRA_ORDER;
            if (strcmp(line, "# version: 2.0")) return ECE_EXTRA_UNSUPPORTED;
            v2 = true;
        } else if (!strcmp(line, "# 'uniqueID, value' pair")) {
            if (rows) return ECE_EXTRA_AMBIGUOUS;
            rows = true;
        } else if (*line != '#') {
            if (!rows) return ECE_EXTRA_ORDER;
            if (++total > ECE_EXTRA_ROWS) return ECE_EXTRA_LIMIT;
            const char *key = field(&line, ',');
            bool negative = *key == '-';
            unsigned id;
            double value;
            if (!number(key + negative, &id) || (negative && !id) ||
                !decimal(field(&line, ','), negative, &value) || line) return ECE_EXTRA_MALFORMED;
            unsigned bit = id + (negative ? 65536u : 0);
            if (seen[bit / 8] & (1u << (bit % 8))) return ECE_EXTRA_AMBIGUOUS;
            seen[bit / 8] |= 1u << (bit % 8);
            EceHumanGroup group = ece_extra_human_group(negative ? -(int)id : (int)id);
            ++result->rows[group];
            result->nonzero[group] += value != 0;
            if (human ? group >= ECE_HUMAN_STOCK : group != ECE_HUMAN_CME) {
                ++info->unsupported;
                info->unsupported_nonzero += value != 0;
                continue;
            }
            if (fabs(value) > 1) return ECE_EXTRA_INVALID;
            size_t i = 0;
            while (i < count && pairs[i].id != id) ++i;
            if (i == count) {
                ++info->omitted;
                info->omitted_nonzero += value != 0;
                continue;
            }
            pairs[i].coefficient = value;
            ++info->selected;
            info->selected_nonzero += value != 0;
        }
    }
    if (!rows) return ECE_EXTRA_MALFORMED;
    return info->selected == count ? ECE_EXTRA_OK : ECE_EXTRA_NO_VALUE;
}

static EceExtraStatus subset(const EceExtraInput *input, EceExtraBytes slot, const uint16_t *ids,
                             size_t count, double *xyz, size_t xyz_count, Pair *pairs, bool human,
                             void *summary) {
    if (!input || !ids || !count || !summary || !xyz || !slot.bytes || !slot.length)
        return ECE_EXTRA_INVALID;
    if (count > (human ? ECE_HUMAN_PAIRS : ECE_EXTRA_COVERED) || slot.length > ECE_EXTRA_SLOT_LIMIT)
        return ECE_EXTRA_LIMIT;
    size_t summary_size = human ? sizeof(EceHumanSummary) : sizeof(EceExtraSummary);
    for (size_t i = 0; i < count; ++i) {
        EceHumanGroup group = ece_extra_human_group(ids[i]);
        if (!human && group != ECE_HUMAN_CME) return ECE_EXTRA_UNSUPPORTED;
        if (group == ECE_HUMAN_DUPLICATE) return ECE_EXTRA_AMBIGUOUS;
        if (group == ECE_HUMAN_ONE_SIDED || group == ECE_HUMAN_ABSENT) return ECE_EXTRA_NO_PAIR;
        if (group >= ECE_HUMAN_STOCK) return ECE_EXTRA_UNSUPPORTED;
        if (i && ids[i] == ids[i-1]) return ECE_EXTRA_AMBIGUOUS;
        if (i && ids[i] < ids[i-1]) return ECE_EXTRA_ORDER;
        pairs[i].id = ids[i];
        pairs[i].group = group;
    }
    Shape head = {0};
    EceHumanSummary result = {0};
    EceExtraStatus error = coefficients(slot, pairs, count, human, &result);
    if (!error) error = resolve(input, pairs, count, &head);
    if (error) return error;
    if (xyz_count < 3*head.vertices) return ECE_EXTRA_LIMIT;
    size_t bytes = 3*head.vertices * sizeof *xyz;
    if (overlap(xyz, bytes, slot.bytes, slot.length) || overlap(xyz, bytes, ids, count * sizeof *ids) ||
        overlap(summary, summary_size, slot.bytes, slot.length) ||
        overlap(summary, summary_size, ids, count * sizeof *ids)) return ECE_EXTRA_INVALID;
    error = check_outputs(input, xyz, bytes, summary, summary_size);
    if (!error) error = compose(head, pairs, count, xyz, &result.total.moved);
    if (!error) {
        result.total.vertices = (uint16_t)head.vertices;
        if (human) *(EceHumanSummary *)summary = result;
        else *(EceExtraSummary *)summary = result.total;
    }
    return error;
}

EceExtraStatus ece_extra_subset_preview(const EceExtraInput *input, EceExtraBytes slot,
                                        const uint16_t *ids, size_t count, double *xyz, size_t xyz_count,
                                        EceExtraSummary *summary) {
    Pair pairs[ECE_EXTRA_COVERED] = {0};
    return subset(input, slot, ids, count, xyz, xyz_count, pairs, false, summary);
}

EceExtraStatus ece_extra_human_preview(const EceExtraInput *input, EceExtraBytes slot,
                                       const uint16_t *ids, size_t count, double *xyz, size_t xyz_count,
                                       EceHumanSummary *summary) {
    Pair pairs[ECE_HUMAN_PAIRS] = {0};
    return subset(input, slot, ids, count, xyz, xyz_count, pairs, true, summary);
}
