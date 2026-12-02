/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_ece_slot.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <inttypes.h>

int main(int argc,char **argv) {
    if (argc!=2) return 2;
    if (!strcmp(argv[1],"--ids")) {
        for (unsigned i=0;i<SKYRIM_ECE_STOCK_FIELDS;++i) printf("%u ",skyrim_ece_slot_field_id(i));
        return skyrim_ece_slot_field_id(SKYRIM_ECE_STOCK_FIELDS)!=0;
    }
    FILE *f=fopen(argv[1],"rb");
    if (!f) return 2;
    char *buf=malloc(SKYRIM_ECE_SLOT_LIMIT+1);
    if (!buf) { fclose(f); return 2; }
    size_t n=fread(buf,1,SKYRIM_ECE_SLOT_LIMIT+1,f);
    if (ferror(f) || fclose(f)) { free(buf); return 2; }
    SkyrimEceStockFace face,original;
    memset(&face,0x5A,sizeof face); memcpy(&original,&face,sizeof face);
    SkyrimEceSlotStatus result=skyrim_ece_slot_face_preview(buf,n,&face); free(buf);
    printf("%u\n",(unsigned)result);
    if (result!=SKYRIM_ECE_SLOT_OK) return memcmp(&original,&face,sizeof face)!=0;
    printf("%" PRIu32 " %" PRIu32 "\n",face.present,face.other_rows);
    for (unsigned i=0;i<SKYRIM_ECE_STOCK_FIELDS;++i) {
        uint32_t bits;
        memcpy(&bits,&face.value[i],4);
        printf("%08" PRIx32 " ",bits);
    }
    return 0;
}
