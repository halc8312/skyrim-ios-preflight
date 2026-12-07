/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_hdt_xml.h"
#include "bsa_classic.h"
#include "mesh_opt_core.h"
#include "mod_plugins.h"
#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <unistd.h>
#include <libxml/hash.h>
#include <libxml/parser.h>
#include <libxml/tree.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static bool element(xmlNodePtr node, const char *name) {
    return node && node->type == XML_ELEMENT_NODE && !node->ns && xmlStrEqual(node->name, BAD_CAST name);
}

static bool property_is(xmlNodePtr node, const char *property, const char *expected) {
    xmlChar *value = xmlGetProp(node, BAD_CAST property);
    bool equal = xmlStrEqual(value, BAD_CAST expected);
    xmlFree(value);
    return equal;
}

static bool decimal(const xmlChar *text, unsigned *out) {
    if (!text || !*text) return false;
    unsigned number = 0;
    while (*text) {
        if (*text < '0' || *text > '9' || number > SKYRIM_HDT_XML_LIMIT / 10) return false;
        number = number * 10 + (*text++ - '0');
    }
    if (number > SKYRIM_HDT_XML_LIMIT) return false;
    *out = number;
    return true;
}

static bool xml_space(xmlChar ch) { return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r'; }

static bool plain(xmlNodePtr parameter) {
    if (!parameter) return false;
    for (xmlNodePtr child = parameter->children; child; child = child->next)
        if (child->type != XML_TEXT_NODE && child->type != XML_COMMENT_NODE && child->type != XML_CDATA_SECTION_NODE)
            return false;
    return true;
}

static bool references(xmlNodePtr parameter, xmlHashTablePtr objects, const char *class_name,
                       xmlNodePtr *targets, unsigned capacity, unsigned expected, unsigned *out) {
    if (!plain(parameter)) return false;
    xmlChar *declared = xmlGetProp(parameter, BAD_CAST "numelements");
    unsigned count = 0, declared_count = 0;
    bool ok = true;
    if (expected == UINT32_MAX) ok = decimal(declared, &expected);
    else if (declared) ok = decimal(declared, &declared_count) && declared_count == expected;
    xmlFree(declared);
    xmlChar *refs = xmlNodeGetContent(parameter);
    if (!refs) return false;
    xmlChar *p = refs;
    while (ok && *p) {
        while (xml_space(*p)) ++p;
        if (!*p) break;
        xmlChar *name = p;
        while (*p && !xml_space(*p)) ++p;
        if (*p) *p++ = 0;
        xmlNodePtr target = xmlHashLookup(objects, name);
        ok = target && property_is(target, "class", class_name) && count < expected;
        if (ok && count < capacity) targets[count] = target;
        ++count;
    }
    xmlFree(refs);
    if (!ok || count != expected) return false;
    *out = count;
    return true;
}

static xmlNodePtr parameter(xmlNodePtr obj, const char *name) {
    xmlNodePtr result = NULL;
    for (xmlNodePtr n = obj->children; n; n = n->next) {
        if (!element(n, "hkparam") || !property_is(n, "name", name)) continue;
        if (result) return NULL;
        result = n;
    }
    return result;
}

static bool read_bindings(xmlHashTablePtr objects, xmlNodePtr *bodies, xmlNodePtr *pairs, SkyrimHdtSystem *info) {
    if (!info->bodies || info->bodies > HDT_BODY_LIMIT || info->constraints > HDT_PAIR_LIMIT) return false;
    for (unsigned i = 0; i < info->bodies; ++i) {
        for (unsigned j = 0; j < i; ++j) if (bodies[j] == bodies[i]) return false;
        xmlNodePtr name = parameter(bodies[i], "name");
        if (!plain(name)) return false;
        xmlChar *text = xmlNodeGetContent(name);
        int len = xmlStrlen(text);
        bool valid = len > 0 && len < HDT_BONE_NAME;
        for (int k = 0; valid && k < len; ++k) valid = text[k] >= 32 && text[k] < 127;
        if (valid) memcpy(info->names[i], text, (size_t)len + 1);
        xmlFree(text);
        if (!valid) return false;
    }
    for (unsigned i = 0; i < info->constraints; ++i) {
        for (unsigned j = 0; j < i; ++j) if (pairs[i] == pairs[j]) return false;
        unsigned count;
        xmlNodePtr endpoints[2] = {NULL, NULL}, data;
        if (!references(parameter(pairs[i], "entities"), objects, "hkpRigidBody", endpoints, 2, 2, &count) ||
            endpoints[0] == endpoints[1] ||
            !references(parameter(pairs[i], "data"), objects, "hkpGenericConstraintData", &data, 1, 1, &count))
            return false;
        for (unsigned k = 0; k < 2; ++k) {
            unsigned j = 0;
            while (j < info->bodies && endpoints[k] != bodies[j]) ++j;
            if (j == info->bodies) return false;
            info->endpoints[i][k] = j;
        }
    }
    return true;
}

static xmlNodePtr object_parameter(xmlNodePtr object, const char *name) {
    xmlNodePtr field = parameter(object, name), found = NULL;
    if (!field) return NULL;
    for (xmlNodePtr n = field->children; n; n = n->next) {
        if (n->type == XML_COMMENT_NODE || (n->type == XML_TEXT_NODE && xmlIsBlankNode(n))) continue;
        if (found || !element(n, "hkobject")) return NULL;
        found = n;
    }
    return found;
}

static void skip_space(const xmlChar **text) {
    while (xml_space(**text)) ++*text;
}

/* The reviewed pack uses decimal vectors. Accept a bounded integer and
 * fractional part without relying on the process locale. */
static bool read_number(const xmlChar **text, double *out) {
    const xmlChar *s = *text;
    bool negative = *s == '-';
    if (*s == '+' || negative) ++s;
    if (*s < '0' || *s > '9') return false;
    unsigned digits = 0;
    double value = 0;
    while (*s >= '0' && *s <= '9') {
        if (++digits > 9) return false;
        value = value * 10 + (*s++ - '0');
    }
    if (*s == '.') {
        ++s;
        if (*s < '0' || *s > '9') return false;
        double fraction = 0, divisor = 1;
        digits = 0;
        while (*s >= '0' && *s <= '9') {
            if (++digits > 9) return false;
            fraction = fraction * 10 + (*s++ - '0');
            divisor *= 10;
        }
        value += fraction / divisor;
    }
    *text = s;
    *out = negative ? -value : value;
    return true;
}

static bool read_vectors(xmlNodePtr node, unsigned groups, unsigned width, double *values) {
    if (!plain(node)) return false;
    xmlChar *content = xmlNodeGetContent(node);
    if (!content) return false;
    const xmlChar *s = content;
    bool ok = true;
    for (unsigned group = 0; ok && group < groups; ++group) {
        skip_space(&s);
        if (*s++ != '(') { ok = false; break; }
        for (unsigned i = 0; ok && i < width; ++i) {
            if (i && !xml_space(*s)) { ok = false; break; }
            skip_space(&s);
            ok = read_number(&s, &values[group * width + i]);
        }
        if (ok) { skip_space(&s); ok = *s++ == ')'; }
    }
    if (ok) { skip_space(&s); ok = !*s; }
    xmlFree(content);
    return ok;
}

static bool vector_is(xmlNodePtr node, unsigned groups, unsigned width, const double *expected) {
    double actual[12];
    if (!read_vectors(node, groups, width, actual)) return false;
    for (unsigned i = 0; i < groups * width; ++i)
        if (expected[i] != actual[i]) return false;
    return true;
}

static bool read_local_center(xmlNodePtr body, unsigned index, float out[3], bool *template) {
    xmlNodePtr motion = object_parameter(body, "motion");
    xmlNodePtr state = motion ? object_parameter(motion, "motionState") : NULL;
    xmlNodePtr swept = state ? object_parameter(state, "sweptTransform") : NULL;
    double value[4];
    if (!swept || !read_vectors(parameter(swept, "centerOfMassLocal"), 1, 4, value) || value[3] != 0)
        return false;
    for (unsigned i = 0; i < 3; ++i) out[i] = (float)value[i];
    if (*template) {
        static const double identity[] = {1,0,0, 0,1,0, 0,0,1, 0,0,0};
        static const double orientation[] = {0,0,0,1};
        const double center[] = {0, index < 4 ? 0 : index < 6 ? 2 : -2, 0, 0};
        /* The original templates already express these vectors in the local
         * frame. Do not apply the reviewed formula to other initial states. */
        *template = value[0] == center[0] && value[1] == center[1] && value[2] == center[2] &&
                    vector_is(parameter(state, "transform"), 4, 3, identity) &&
                    vector_is(parameter(swept, "centerOfMass0"), 1, 4, center) &&
                    vector_is(parameter(swept, "centerOfMass1"), 1, 4, center) &&
                    vector_is(parameter(swept, "rotation0"), 1, 4, orientation) &&
                    vector_is(parameter(swept, "rotation1"), 1, 4, orientation);
    }
    return true;
}

static SkyrimHdtXmlStatus inspect(xmlNodePtr root, xmlHashTablePtr objects, SkyrimHdtSystem *out,
                                   SkyrimHdtMassCenters *centers) {
    if (!element(root, "hkpackfile") || !property_is(root, "classversion", "9") ||
        !property_is(root, "contentsversion", "hk_2013.1.0-r1")) return HDT_XML_UNRECOGNIZED;
    xmlNodePtr section = NULL;
    for (xmlNodePtr n = root->children; n; n = n->next) {
        if (!element(n, "hksection") || !property_is(n, "name", "__data__")) continue;
        if (section) return HDT_XML_INVALID;
        section = n;
    }
    if (!section) return HDT_XML_INVALID;
    for (xmlNodePtr n = section->children; n; n = n->next) {
        if (!element(n, "hkobject")) continue;
        xmlChar *name = xmlGetProp(n, BAD_CAST "name");
        bool added = name && *name == '#' && name[1] && xmlHashAddEntry(objects, name, n) == 0;
        xmlFree(name);
        if (!added) return HDT_XML_INVALID;
    }
    xmlChar *name = xmlGetProp(root, BAD_CAST "toplevelobject");
    xmlNodePtr system = name ? xmlHashLookup(objects, name) : NULL;
    xmlFree(name);
    if (!system) return HDT_XML_INVALID;
    if (!property_is(system, "class", "hkpPhysicsSystem")) return HDT_XML_UNRECOGNIZED;
    bool bodies = false, constraints = false;
    SkyrimHdtSystem info = {0};
    xmlNodePtr body_nodes[HDT_BODY_LIMIT], pair_nodes[HDT_PAIR_LIMIT];
    for (xmlNodePtr n = system->children; n; n = n->next) {
        if (!element(n, "hkparam")) continue;
        if (property_is(n, "name", "rigidBodies")) {
            if (bodies || !references(n, objects, "hkpRigidBody", body_nodes, HDT_BODY_LIMIT, UINT32_MAX, &info.bodies)) return HDT_XML_INVALID;
            bodies = true;
        } else if (property_is(n, "name", "constraints")) {
            if (constraints || !references(n, objects, "hkpConstraintInstance", pair_nodes, HDT_PAIR_LIMIT, UINT32_MAX, &info.constraints)) return HDT_XML_INVALID;
            constraints = true;
        }
    }
    if (!bodies || !constraints) return HDT_XML_INVALID;
    info.bindings_known = read_bindings(objects, body_nodes, pair_nodes, &info);
    if (centers && info.bindings_known) {
        SkyrimHdtMassCenters extracted = {
            .known = true, .default_template = info.bodies == HDT_DEFAULT_BODY_COUNT
        };
        for (unsigned i = 0; i < info.bodies; ++i)
            if (!read_local_center(body_nodes[i], i, extracted.local[i], &extracted.default_template)) {
                extracted.known = false;
                break;
            }
        if (extracted.known) *centers = extracted;
    }
    *out = info;
    return HDT_XML_SYSTEM;
}

static SkyrimHdtXmlStatus read_system(const unsigned char *data, size_t size, SkyrimHdtSystem *out,
                                      SkyrimHdtMassCenters *centers) {
    if (!out) return HDT_XML_INVALID;
    *out = (SkyrimHdtSystem){0};
    if (!data || !size || size > SKYRIM_HDT_XML_LIMIT || memchr(data, 0, size)) return HDT_XML_INVALID;
    /* HDT's packfile uses ASCII XML. Decline DTD inputs before handing bytes
     * to libxml, regardless of process-wide parser defaults. */
    const char doctype[] = "<!DOCTYPE";
    for (size_t i = 0; i + sizeof doctype - 1 <= size; ++i)
        if (data[i] == '<' && !memcmp(data + i, doctype, sizeof doctype - 1)) return HDT_XML_UNRECOGNIZED;
    xmlDocPtr doc = xmlReadMemory((const char *)data, (int)size, NULL, "UTF-8",
                                  XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING);
    if (!doc) return HDT_XML_INVALID;
    xmlHashTablePtr objects = xmlHashCreate(32);
    SkyrimHdtXmlStatus status = objects ? inspect(xmlDocGetRootElement(doc), objects, out, centers) : HDT_XML_INVALID;
    if (objects) xmlHashFree(objects, NULL);
    xmlFreeDoc(doc);
    return status;
}

SkyrimHdtXmlStatus skyrim_hdt_xml_system(const unsigned char *data, size_t size, SkyrimHdtSystem *out) {
    return read_system(data, size, out, NULL);
}

SkyrimHdtXmlStatus skyrim_hdt_xml_mass_centers(const unsigned char *data, size_t size,
                                               SkyrimHdtSystem *out, SkyrimHdtMassCenters *centers) {
    if (!centers) return HDT_XML_INVALID;
    *centers = (SkyrimHdtMassCenters){0};
    return read_system(data, size, out, centers);
}

static float dot3(const float a[3], const float b[3]) {
    return a[0]*b[0] + a[1]*b[1] + a[2]*b[2];
}

bool skyrim_hdt_place_mass_center(const SkyrimSkeletonPose *bone, const float local_center[3],
                                   SkyrimHdtBodyStart *out) {
    if (!local_center || !out || !skyrim_nif_pose_valid(bone)) return false;
    const float (*r)[3] = bone->rotation;
    for (unsigned i = 0; i < 3; ++i)
        if (!isfinite(local_center[i])) return false;
    /* hdt-pe: the node's scale affects body-local geometry; it does not
     * multiply the already-world-space node translation. */
    const float scale_to_havok = 0.01425f;
    const float local_scale = bone->scale * scale_to_havok;
    if (local_scale <= 0) return false;
    float scaled[3];
    for (unsigned i = 0; i < 3; ++i) scaled[i] = local_center[i] * local_scale;
    SkyrimHdtBodyStart result;
    for (unsigned i = 0; i < 3; ++i) {
        result.origin[i] = bone->translation[i] * scale_to_havok;
        result.center[i] = result.origin[i] + dot3(r[i], scaled);
        if (!isfinite(result.center[i])) return false;
    }
    *out = result;
    return true;
}

static SkyrimBsa *vanilla_archive(const char *data) {
    char path[4096];
    if (skyrim_plugin_lookup_child_path(data, "Skyrim - Meshes.bsa", path, sizeof path) != 1) return NULL;
    const char *base = strrchr(path, '/');
    int fd = open(data, O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return NULL;
    SkyrimBsa *archive = NULL;
    skyrim_bsa_open_at_limited(fd, base ? base + 1 : path, 64u * 1024u * 1024u, &archive);
    close(fd);
    return archive;
}

static bool vanilla_skeleton(SkyrimBsa *archive, bool female, unsigned char **bytes, size_t *size) {
    size_t match = SIZE_MAX;
    const char *path = skyrim_hdt_skeleton_path(female);
    for (size_t i = 0; i < skyrim_bsa_count(archive); ++i) {
        if (strcmp(skyrim_bsa_name(archive, i), path)) continue;
        if (match != SIZE_MAX) return false;
        match = i;
    }
    return match != SIZE_MAX && skyrim_bsa_read_limited(archive, match, HDT_SKELETON_LIMIT, bytes, size) == 0;
}

static bool default_bindings(const SkyrimHdtSystem *system) {
    static const char *const names[HDT_DEFAULT_BODY_COUNT] = {
        "NPC L PreBreast", "NPC R PreBreast", "NPC L PreButt", "NPC R PreButt",
        "NPC L Breast", "NPC R Breast", "NPC L Butt", "NPC R Butt"
    };
    if (system->bodies != HDT_DEFAULT_BODY_COUNT || system->constraints != 4) return false;
    for (unsigned i = 0; i < HDT_DEFAULT_BODY_COUNT; ++i)
        if (strcmp(system->names[i], names[i])) return false;
    for (unsigned i = 0; i < 4; ++i)
        if (system->endpoints[i][0] != i + 4 || system->endpoints[i][1] != i) return false;
    return true;
}

void skyrim_hdt_inspect_skeletons(const SkyrimHdtSystem *system, const char *const *roots,
                                  size_t count, bool first_is_original, const SkyrimHdtMassCenters *centers,
                                  SkyrimHdtSkeleton result[2]) {
    if (!result) return;
    memset(result, 0, 2 * sizeof *result);
    if (!system || !system->bindings_known || !system->bodies || system->bodies > HDT_BODY_LIMIT ||
        system->constraints > HDT_PAIR_LIMIT || !roots || !count) return;
    const char *names[HDT_BODY_LIMIT];
    for (unsigned i = 0; i < system->bodies; ++i) names[i] = system->names[i];
    bool check_starts = centers && centers->known && centers->default_template && default_bindings(system);
    SkyrimBsa *archive = NULL;
    bool attempted = false;
    for (unsigned sex = 0; sex < 2; ++sex) {
        SkyrimHdtSkeleton *s = &result[sex];
        unsigned char *bytes = NULL;
        size_t size = 0;
        int found = skyrim_hdt_loose_skeleton_read(roots, count, sex != 0, &s->provider, &bytes, &size);
        if (found) {
            if (s->provider != SIZE_MAX) s->source = HDT_SOURCE_LOOSE;
        } else if (first_is_original) {
            if (!attempted) {
                archive = vanilla_archive(roots[0]);
                attempted = true;
            }
            if (archive && vanilla_skeleton(archive, sex != 0, &bytes, &size)) s->source = HDT_SOURCE_VANILLA_BSA;
        }
        SkyrimSkeletonPose poses[HDT_DEFAULT_BODY_COUNT];
        s->inspected = skyrim_classic_skeleton_poses(bytes, size, names, system->bodies, s->hits,
                                                      check_starts ? poses : NULL);
        free(bytes);
        if (!s->inspected) continue;
        for (unsigned i = 0; i < system->bodies; ++i) s->matched_bodies += s->hits[i] == 1;
        for (unsigned j = 0; j < system->constraints; ++j) {
            const unsigned *e = system->endpoints[j];
            if (e[0] < system->bodies && e[1] < system->bodies &&
                strcmp(names[e[0]], names[e[1]]) && s->hits[e[0]] == 1 && s->hits[e[1]] == 1)
                ++s->matched_pairs;
        }
        if (check_starts && s->matched_bodies == HDT_DEFAULT_BODY_COUNT && s->matched_pairs == system->constraints) {
            SkyrimHdtBodyStart starts[HDT_DEFAULT_BODY_COUNT];
            unsigned i = 0;
            while (i < HDT_DEFAULT_BODY_COUNT && skyrim_hdt_place_mass_center(&poses[i], centers->local[i], &starts[i])) ++i;
            if (i == HDT_DEFAULT_BODY_COUNT) {
                memcpy(s->starts, starts, sizeof starts);
                s->starts_known = true;
            }
        }
    }
    if (archive) skyrim_bsa_close(archive);
}

void skyrim_hdt_log_inspection(int found, SkyrimHdtXmlStatus status, const SkyrimHdtSystem *system,
                               const SkyrimHdtSkeleton result[2]) {
    const char *xml = "invalid";
    if (found == 0) xml = "absent";
    else if (found < 0) xml = "unreadable";
    else if (status == HDT_XML_UNRECOGNIZED) xml = "unrecognized";
    else if (status == HDT_XML_SYSTEM) xml = system->bindings_known ? "bound" : "unbound";
    fprintf(stderr, "IOS_HDT_XML schema=1 result=%s\n", xml);
    if (found != 1 || status != HDT_XML_SYSTEM || !system->bindings_known) return;
    for (unsigned sex = 0; sex < 2; ++sex) {
        const SkyrimHdtSkeleton *s = &result[sex];
        const char *source = "unresolved";
        if (s->source == HDT_SOURCE_LOOSE) source = "loose";
        if (s->source == HDT_SOURCE_VANILLA_BSA) source = "original_bsa";
        const char *pose = s->starts_known ? "calculated" : s->inspected ? "unconfirmed" : "unreadable";
        fprintf(stderr, "IOS_HDT_REST schema=1 sex=%s source=%s pose=%s matched_bones=%u matched_pairs=%u\n",
                sex ? "female" : "male", source, pose, s->matched_bodies, s->matched_pairs);
    }
}
