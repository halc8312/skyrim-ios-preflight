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

int main(int argc,char **argv) {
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
        unsigned examined=0;
        for (unsigned i=0;i<ECE_NAMED_COUNT;++i) {
            assert(rows[i].id==ece_named_id(i));
            for (unsigned sign=0;sign<2;++sign)
                assert(!rows[i].triples[sign] || (rows[i].known_sides & (1u<<sign)));
            if (rows[i].id==92) {
                printf("%u %d %d ",rows[i].known_sides,rows[i].triples[0]!=NULL,rows[i].triples[1]!=NULL);
                ++examined;
            }
        }
        assert(examined==1);
        puts("ok");
        free(storage);
    }
    close(data);
    return 0;
}
