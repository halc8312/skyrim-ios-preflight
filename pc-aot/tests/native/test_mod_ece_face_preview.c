/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_ece_slot.h"
#include "mod_ece_picking.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <inttypes.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

static int edit_bytes(const char *slot, size_t length, int argc, char **argv) {
    SkyrimEceStockFace desired = {0};
    if (argc % 2) return 2;
    for (int i = 0; i < argc; i += 2) {
        char *end;
        unsigned long field = strtoul(argv[i], &end, 10);
        if (*end || field >= SKYRIM_ECE_STOCK_FIELDS) return 2;
        desired.present |= UINT32_C(1) << field;
        desired.value[field] = strtof(argv[i + 1], &end);
        if (*end) return 2;
    }
    size_t needed = SIZE_MAX, written = SIZE_MAX;
    SkyrimEceSlotStatus status = skyrim_ece_slot_edit(slot, length, &desired, desired.present, NULL, 0, &needed);
    if (status != SKYRIM_ECE_SLOT_OK) {
        char unchanged[32], out[32];
        memset(unchanged, '!', sizeof unchanged);
        memcpy(out, unchanged, sizeof out);
        if (needed != SIZE_MAX ||
            skyrim_ece_slot_edit(slot, length, &desired, desired.present, out, sizeof out, &written) != status ||
            written != SIZE_MAX || memcmp(unchanged, out, sizeof out)) return 3;
        return 64 + status;
    }
    if (!needed) return 3;
    char *out = malloc(needed + 2);
    if (!out) return 2;
    memset(out, '!', needed + 2);
    if (skyrim_ece_slot_edit(slot, length, &desired, desired.present, out + 1, needed - 1, &written) !=
        SKYRIM_ECE_SLOT_SHORT_BUFFER || written != SIZE_MAX) { free(out); return 3; }
    for (size_t i = 0; i < needed + 2; ++i)
        if (out[i] != '!') { free(out); return 3; }
    if (skyrim_ece_slot_edit(slot, length, &desired, desired.present, out + 1, needed, &written) !=
        SKYRIM_ECE_SLOT_OK || written != needed || out[0] != '!' || out[needed + 1] != '!' ||
        fwrite(out + 1, 1, needed, stdout) != needed) { free(out); return 3; }
    free(out);
    return 0;
}

static int check_bad_arguments(void) {
    char slot[] = "# CharacterMakingExtender face data\n# 'uniqueID, value' pair\n12, 0\n";
    char copy[sizeof slot];
    memcpy(copy, slot, sizeof slot);
    size_t length = sizeof slot - 1, result_length = SIZE_MAX;
    SkyrimEceStockFace desired = {0};
    if (skyrim_ece_slot_edit(slot, length, &desired, 2, NULL, 0, &result_length) != SKYRIM_ECE_SLOT_FIELD_ABSENT ||
        skyrim_ece_slot_edit(slot, length, &desired, UINT32_C(1) << 31, NULL, 0, &result_length) != SKYRIM_ECE_SLOT_BAD_EDIT ||
        skyrim_ece_slot_edit(slot, length, &desired, 0, NULL, 1, &result_length) != SKYRIM_ECE_SLOT_BAD_EDIT ||
        skyrim_ece_slot_edit(slot, length, &desired, 0, slot, length, &result_length) != SKYRIM_ECE_SLOT_BAD_EDIT ||
        skyrim_ece_slot_edit(slot, length, &desired, 0, NULL, 0, NULL) != SKYRIM_ECE_SLOT_BAD_EDIT ||
        result_length != SIZE_MAX || memcmp(copy, slot, sizeof slot)) return 3;
    return 0;
}

static int check_taps(void) {
    const EcePreviewPoint points[] = {{0,0},{4,0},{0,4},{0,0},{0,4},{4,0}};
    const uint16_t indices[] = {0,1,2,3,4,5,0,0,0};
    const EceFaceOrder order[] = {{0,0},{1,1},{2,2}};
    EceVertexInfluence weights[6] = {0};
    for (int i=0; i<3; ++i) weights[i].score[2] = 1;
    weights[3].score[1] = 1;
    weights[4].score[3] = weights[5].score[3] = 1;
    if (ece_preview_pick((EcePreviewPoint){3,0.2}, points,order,3,indices,weights) != 3 ||
        ece_preview_pick((EcePreviewPoint){0.1,0.2}, points,order,3,indices,weights) != 1 ||
        ece_preview_pick((EcePreviewPoint){3,3}, points,order,3,indices,weights) != -1) return 3;
    memset(weights+3, 0, 3*sizeof *weights);
    weights[3].score[4] = 0.001f;
    if (ece_preview_pick((EcePreviewPoint){0.1,0.2}, points,order,3,indices,weights) != -1) return 3;
    /* The front triangle uses IDs 3..5 in reverse winding. The degenerate
     * triangle covers nothing, and a fully ineligible triangle blocks taps
     * to any editable surface behind it. */
    if (ece_preview_pick_vertex((EcePreviewPoint){3,0.2}, points,order,3,indices,6) != 5 ||
        ece_preview_pick_vertex((EcePreviewPoint){3,0.2}, points,order,3,indices,5) != 3 ||
        ece_preview_pick_vertex((EcePreviewPoint){0.1,0.2}, points,order,3,indices,3) != -1 ||
        ece_preview_pick_vertex((EcePreviewPoint){3,3}, points,order,3,indices,6) != -1 ||
        ece_preview_pick_vertex((EcePreviewPoint){2,2}, points,order,3,indices,6) != 3) return 3;
    return 0;
}

int main(int argc,char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--preview-taps")) return check_taps();
    if (argc == 2 && !strcmp(argv[1], "--edit-contract")) return check_bad_arguments();
    const int editing = argc >= 3 && !strcmp(argv[1], "--edit");
    if (!editing && argc!=2) return 2;
#ifdef _WIN32
    if (editing && _setmode(_fileno(stdout), _O_BINARY) == -1) return 2;
#endif
    if (!strcmp(argv[1],"--ids")) {
        for (unsigned i=0;i<SKYRIM_ECE_STOCK_FIELDS;++i) printf("%u ",skyrim_ece_slot_field_id(i));
        return skyrim_ece_slot_field_id(SKYRIM_ECE_STOCK_FIELDS)!=0;
    }
    FILE *f=fopen(argv[editing ? 2 : 1],"rb");
    if (!f) return 2;
    char *buf=malloc(SKYRIM_ECE_SLOT_LIMIT+1);
    if (!buf) { fclose(f); return 2; }
    size_t n=fread(buf,1,SKYRIM_ECE_SLOT_LIMIT+1,f);
    if (ferror(f) || fclose(f)) { free(buf); return 2; }
    if (editing) {
        int status = edit_bytes(buf, n, argc - 3, argv + 3);
        free(buf);
        return status;
    }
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
