/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_hdt_xml.h"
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

static bool count_refs(xmlNodePtr parameter, xmlHashTablePtr objects, const char *class_name, unsigned *out) {
    for (xmlNodePtr child = parameter->children; child; child = child->next)
        if (child->type != XML_TEXT_NODE && child->type != XML_COMMENT_NODE && child->type != XML_CDATA_SECTION_NODE)
            return false;
    xmlChar *declared = xmlGetProp(parameter, BAD_CAST "numelements");
    unsigned expected = 0, count = 0;
    bool ok = decimal(declared, &expected);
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
        ok = target && property_is(target, "class", class_name) && ++count <= expected;
    }
    xmlFree(refs);
    if (!ok || count != expected) return false;
    *out = count;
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
    for (xmlNodePtr n = system->children; n; n = n->next) {
        if (!element(n, "hkparam")) continue;
        if (property_is(n, "name", "rigidBodies")) {
            if (bodies || !count_refs(n, objects, "hkpRigidBody", &info.bodies)) return HDT_XML_INVALID;
            bodies = true;
        } else if (property_is(n, "name", "constraints")) {
            if (constraints || !count_refs(n, objects, "hkpConstraintInstance", &info.constraints)) return HDT_XML_INVALID;
            constraints = true;
        }
    }
    if (!bodies || !constraints) return HDT_XML_INVALID;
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
