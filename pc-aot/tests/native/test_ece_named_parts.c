/* SPDX-License-Identifier: GPL-3.0-only */
#define _POSIX_C_SOURCE 200809L
#include "mod_ece_named_parts.h"
#include "ece_tri_file.h"
#include <assert.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef __APPLE__
#include <CommonCrypto/CommonDigest.h>
#else
/* OpenSSL's public one-shot API; the test links the system runtime. */
extern unsigned char *SHA256(const unsigned char *,size_t,unsigned char *);
#endif

static bool hash_bytes(const void *bytes,size_t length,uint8_t out[32]) {
#ifdef __APPLE__
    return length<=UINT32_MAX && CC_SHA256(bytes,(CC_LONG)length,out)!=NULL;
#else
    return SHA256(bytes,length,out)!=NULL;
#endif
}

static void check_authored_part(const char *path) {
    static const char config[]=
        "$OnlyMale,916,100,Left,Right\n"
        "$OnlyFemale,93,0,Left,Right\n"
        "Blink,953,200,NoMorph,Right\n"
        "$Alias,4607,200,Left,Right\n$Alias,4607,200,Left,Right\n"
        "$Conflict,907,200,Left,NoMorph\n$Conflict,907,200,Left,Right\n";
    uint8_t tri[4096];
    FILE *f=fopen(path,"rb");
    assert(f);
    size_t size=fread(tri,1,sizeof tri,f);
    assert(size && size<sizeof tri && feof(f));
    fclose(f);
    EceExtraInput input={.ini={(const uint8_t *)config,sizeof config-1},.head={{tri,size}}};
    const unsigned ids[]={93,907,916,953,4607};
    /* Head and Hair edit the same actor setting. Updating the quest twice
     * replaces its value; the other shared slider keeps its original value. */
    const char initial[]="version,2,907,0.000000,4607,0.25";
    char *first=NULL,*second=NULL;
    size_t n=0,m=0;
    assert(ece_quest_face_replace_named(initial,sizeof initial-1,907,-25,&first,&n)==ECE_VERTEX_OK);
    assert(ece_quest_face_replace_named(first,n,907,-75,&second,&m)==ECE_VERTEX_OK);
    EceQuestFace actor;
    assert(ece_quest_face_read(second,m,&actor)==ECE_VERTEX_OK);
    const char *row=strstr(second,",907,");
    assert(row && !strstr(row+1,",907,") && actor.named.value[ece_named_index(907)]==-0.75f);
    assert(actor.named.value[ece_named_index(4607)]==0.25f);
    free(first); free(second);
    for (unsigned sex=0;sex<2;++sex) {
        EceNamedPair rows[5]={0};
        assert(ece_extra_full_part_bank(&input,1,sex!=0,3,ids,5,rows)==ECE_EXTRA_OK);
        assert(rows[0].known_sides==(sex ? 3u : 0u));
        assert(rows[2].known_sides==(sex ? 0u : 3u));
        assert(rows[1].known_sides==3 && rows[1].triples[0] && !rows[1].triples[1]);
        assert(rows[3].known_sides==3 && !rows[3].triples[0] && rows[3].triples[1]);
        assert(rows[4].known_sides==3 && rows[4].triples[0] && rows[4].triples[1]);
    }
}

int main(int argc,char **argv) {
    if (argc==3 && !strcmp(argv[1],"--fixture")) { check_authored_part(argv[2]); return 0; }
    assert(argc==2);
    int data=open(argv[1],O_RDONLY|O_DIRECTORY);
    assert(data>=0);
    unsigned group,female;
    char path[128];
    while (scanf("%u %u %127[^\n]",&group,&female,path)==3) {
        SkyrimEcePart part=skyrim_ece_profile_part(path,strlen(path),false);
        void *storage=NULL;
        EceNamedPair rows[ECE_NAMED_COUNT];
        if (!skyrim_ece_named_part(group,female!=0,part,data,hash_bytes,rows,&storage)) {
            puts("missing");
            continue;
        }
        for (unsigned i=0;i<ECE_NAMED_COUNT;++i) {
            assert(rows[i].id==ece_named_id(i));
            unsigned moved=0;
            for (unsigned sign=0;sign<2;++sign) if (rows[i].triples[sign]) moved |= 1u<<sign;
            assert(!(moved & ~rows[i].known_sides));
            unsigned potential=skyrim_ece_named_sides(group,female!=0,rows[i].id);
            printf("%s%u|%s|%u|%u|%u",i ? ";" : "",rows[i].id,rows[i].label,rows[i].known_sides,moved,potential);
        }
        putchar('\n');
        free(storage);
    }
    close(data);
    return 0;
}
