/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stddef.h>

enum { SKYRIM_HDT_XML_LIMIT = 1024 * 1024 };
typedef enum { HDT_XML_INVALID, HDT_XML_UNRECOGNIZED, HDT_XML_SYSTEM } SkyrimHdtXmlStatus;
typedef struct { unsigned bodies, constraints; } SkyrimHdtSystem;

/* Report the two reference arrays of an HDT PE 14.28 default physics system.
 * No scene, simulation or external XML resource is opened. */
SkyrimHdtXmlStatus skyrim_hdt_xml_system(const unsigned char *data, size_t size, SkyrimHdtSystem *out);

/* Returns 1 with caller-owned bytes, 0 if absent, -1 if the selected file
 * cannot be read. A known provider is returned even for a failed read. */
int skyrim_hdt_default_xml_read(const char *const *roots, size_t count, size_t *provider,
                                unsigned char **bytes, size_t *size);
