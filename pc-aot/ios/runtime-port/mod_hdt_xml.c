/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_hdt_xml.h"
#include "bsa_classic.h"
#include "mesh_opt_core.h"
#include "mod_plugins.h"
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>
#include <libxml/hash.h>
#include <libxml/parser.h>
#include <libxml/tree.h>
#include <stdbool.h>
#include <stdint.h>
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

static SkyrimHdtXmlStatus inspect(xmlNodePtr root, xmlHashTablePtr objects, SkyrimHdtSystem *out) {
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
    *out = info;
    return HDT_XML_SYSTEM;
}

SkyrimHdtXmlStatus skyrim_hdt_xml_system(const unsigned char *data, size_t size, SkyrimHdtSystem *out) {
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
    SkyrimHdtXmlStatus status = objects ? inspect(xmlDocGetRootElement(doc), objects, out) : HDT_XML_INVALID;
    if (objects) xmlHashFree(objects, NULL);
    xmlFreeDoc(doc);
    return status;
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

void skyrim_hdt_inspect_skeletons(const SkyrimHdtSystem *system, const char *const *roots,
                                  size_t count, bool first_is_original, SkyrimHdtSkeleton result[2]) {
    if (!result) return;
    memset(result, 0, 2 * sizeof *result);
    if (!system || !system->bindings_known || !system->bodies || system->bodies > HDT_BODY_LIMIT ||
        system->constraints > HDT_PAIR_LIMIT || !roots || !count) return;
    const char *names[HDT_BODY_LIMIT];
    for (unsigned i = 0; i < system->bodies; ++i) names[i] = system->names[i];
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
        s->inspected = skyrim_classic_skeleton_matches(bytes, size, names, system->bodies, s->hits);
        free(bytes);
        if (!s->inspected) continue;
        for (unsigned i = 0; i < system->bodies; ++i) s->matched_bodies += s->hits[i] == 1;
        for (unsigned j = 0; j < system->constraints; ++j) {
            const unsigned *e = system->endpoints[j];
            if (e[0] < system->bodies && e[1] < system->bodies &&
                strcmp(names[e[0]], names[e[1]]) && s->hits[e[0]] == 1 && s->hits[e[1]] == 1)
                ++s->matched_pairs;
        }
    }
    if (archive) skyrim_bsa_close(archive);
}
