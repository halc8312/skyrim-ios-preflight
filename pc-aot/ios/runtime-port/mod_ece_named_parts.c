/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_ece_named_parts.h"
#include "ece_tri_file.h"
#include <stdlib.h>
#include <string.h>

_Static_assert((int)ECE_EXTRA_NAMED_MAX == (int)ECE_NAMED_COUNT, "Named slider count");
_Static_assert((int)SKYRIM_ECE_NAMED_ASSETS == (int)ECE_EXTRA_SOURCES+1, "INI and TRI spans");

/* Union of nonzero, unambiguous displacements over every assigned target in
 * the three pinned INIs. Each digit is a two-bit mask indexed by ece_named_id;
 * the real-data test independently rebuilds all six rows from the source TRIs. */
unsigned skyrim_ece_named_sides(unsigned group,bool female,unsigned id) {
    static const char sides[3][2][ECE_NAMED_COUNT+1]={
        {
            "1333333333333333333333333333333033333333310322222222222222222222222200223333333333333333333333333320333333",
            "1333333333333333333333333333333333333333312022222222222222222222222233223333333333333333333333333323333333",
        },
        {
            "1333333333333333333333333333333033333333330300000000000000000000000000003333333333333333333333333320333333",
            "1333333333333333333333333333333333333333332022222222222222222222222233223333333333333333333333333323333333",
        },
        {
            "1333333333333333333333333333333033333333310322222222222222222222222200223333333333333333333333333320333333",
            "1333333333333333333333333333333333333333312022222222222222222222222233223333333333333333333333333323333333",
        },
    };
    int index=ece_named_index(id);
    if (index<0 || group<1 || group>3) return 0;
    return (unsigned)(sides[group-1][female][index]-'0');
}

bool skyrim_ece_named_part(unsigned group, bool female, SkyrimEcePart part, int data,
                           bool (*digest)(const void *,size_t,uint8_t[32]),
                           EceNamedPair out[ECE_NAMED_COUNT], void **storage) {
    if (!out || !storage) return false;
    *storage=NULL;
    SkyrimEceNamedAssets assets={0};
    unsigned sources=0, vertices=0;
    if (!skyrim_ece_profile_part_assets(data,group,female,part,digest,&assets,&sources,&vertices))
        return false;
    EceExtraInput input={.ini={assets.data[0],assets.size[0]}};
    for (unsigned i=0;i<sources;++i)
        input.head[i]=(EceExtraBytes){assets.data[i+1],assets.size[i+1]};
    EceNamedPair pairs[ECE_NAMED_COUNT];
    unsigned ids[ECE_NAMED_COUNT];
    for (unsigned i=0;i<ECE_NAMED_COUNT;++i) ids[i]=ece_named_id(i);
    bool ok=ece_extra_full_part_bank(&input,sources,female,vertices,ids,ECE_NAMED_COUNT,pairs)==ECE_EXTRA_OK;
    size_t count=0, stride=vertices*6;
    if (ok) {
        for (unsigned i=0;i<ECE_NAMED_COUNT;++i) {
            if (pairs[i].id!=ece_named_id(i)) { ok=false; break; }
            for (unsigned sign=0;sign<2;++sign) {
                const uint8_t *xyz=pairs[i].triples[sign];
                if (!xyz) continue;
                /* A zero displacement is a verified no-op even if the
                 * optional extension has a record with that name. */
                size_t b=0;
                while (b<stride && !xyz[b]) ++b;
                if (b==stride || pairs[i].scale[sign]==0) pairs[i].triples[sign]=NULL;
                else ++count;
            }
        }
    }
    if (ok && count) {
        uint8_t *dst=malloc(count*stride);
        if (!dst) ok=false;
        else {
            *storage=dst;
            for (unsigned i=0;i<ECE_NAMED_COUNT;++i)
                for (unsigned sign=0;sign<2;++sign) if (pairs[i].triples[sign]) {
                    memcpy(dst,pairs[i].triples[sign],stride);
                    pairs[i].triples[sign]=dst;
                    dst+=stride;
                }
        }
    }
    for (unsigned i=0;i<SKYRIM_ECE_NAMED_ASSETS;++i) free(assets.data[i]);
    if (ok) memcpy(out,pairs,sizeof pairs);
    return ok;
}
