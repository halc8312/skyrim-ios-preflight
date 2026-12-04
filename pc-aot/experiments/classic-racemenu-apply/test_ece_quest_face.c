/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_quest_face.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

int main(void) {
    /* Same names, encoding and order used at the ECE 1.59 quest boundary.
     * Localized race names are not part of this message. */
    const char source[] = "version,2,46,1,-46,0,132,1.25e-7,800,2,-800,996,-10001,8355711,99998, 0";
    EceQuestFace parsed;
    assert(ece_quest_face_read(source, strlen(source), &parsed) == ECE_VERTEX_OK);
    assert(parsed.has_hair && !parsed.hair_rgb && parsed.limited_menu);
    EceQuestFace packed_hair;
    const char signed_argb[]="version,2,-46,-65536", unsigned_argb[]="version,2,-46,4294901760";
    assert(ece_quest_face_read(signed_argb,sizeof signed_argb-1,&packed_hair)==ECE_VERTEX_OK && packed_hair.hair_rgb==0xff0000);
    assert(ece_quest_face_read(unsigned_argb,sizeof unsigned_argb-1,&packed_hair)==ECE_VERTEX_OK && packed_hair.hair_rgb==0xff0000);
    assert(parsed.vertices.offset[1].present && parsed.vertices.vertex_num == 996);
    EceSlotVertices next = parsed.vertices;
    next.offset[1].present = false;
    next.offset[887] = (EceVertexOffset){true, 127,-127,0};
    char *merged = NULL;
    size_t n = 123;
    assert(ece_quest_face_replace_vertices(source, strlen(source), &next, &merged, &n) == ECE_VERTEX_OK);
    assert(n == strlen(merged));
    assert(!strcmp(merged, "version,2,46,1,-46,0,132,1.25e-7,800,2,-800,996,-10887,16646271,99998, 0"));
    assert(ece_quest_face_read(merged, n, &parsed) == ECE_VERTEX_OK);
    assert(parsed.vertices.offset[887].x == 127 && parsed.vertices.offset[887].y == -127 && parsed.vertices.records == 1);
    free(merged);
    merged = NULL;
    n = 123;
    next.vertex_num = 898;
    assert(ece_quest_face_replace_vertices(source, strlen(source), &next, &merged, &n) == ECE_VERTEX_MODEL_MISMATCH);
    next.vertex_num = 996;
    const char color_source[] = "version,2,-46, 0,132,1.25e-7,99998, 0";
    assert(ece_quest_face_replace_hair(color_source, strlen(color_source), 0xaabbcc, &merged, &n) == ECE_VERTEX_OK);
    assert(!strcmp(merged, "version,2,-46, 11189196,132,1.25e-7,99998, 0") && strlen(merged) == n);
    free(merged); merged = NULL;
    const char other[] = "version,2,132,1.25e-7,99998, 0";
    assert(ece_quest_face_replace_hair(other, strlen(other), 0, &merged, &n) == ECE_VERTEX_OK);
    assert(!strcmp(merged, "version,2,132,1.25e-7,-46,0,99998, 0"));
    free(merged); merged = NULL; n = 123;
    assert(ece_quest_face_replace_hair(other, strlen(other), 0x1000000, &merged, &n) == ECE_VERTEX_MALFORMED);
    const char body[] = "version,2,902, -0.10,42,3.141592,99998, 0";
    assert(ece_quest_face_replace_body(body,strlen(body),902,20,&merged,&n)==ECE_VERTEX_OK);
    assert(!strcmp(merged,"version,2,902, 0.20,42,3.141592,99998, 0"));
    EceQuestFace proportions;
    assert(ece_quest_face_read(merged,n,&proportions)==ECE_VERTEX_OK && proportions.body.present==1 &&
           proportions.body.delta[0]==.2f);
    free(merged); merged=NULL;
    assert(ece_quest_face_replace_body(body,strlen(body),909,-99,&merged,&n)==ECE_VERTEX_OK);
    assert(!strcmp(merged,"version,2,902, -0.10,42,3.141592,909,-0.99,99998, 0"));
    free(merged); merged=NULL; n=123;
    const char repeated[]="version,2,903, 0.25,46,1,903,2.5e-1,99998,0";
    assert(ece_quest_face_replace_body(repeated,strlen(repeated),903,-75,&merged,&n)==ECE_VERTEX_OK);
    assert(!strcmp(merged,"version,2,903, -0.75,46,1,903,-0.75,99998,0"));
    free(merged); merged=NULL; n=123;
    assert(ece_quest_face_replace_body(body,strlen(body),905,21,&merged,&n)==ECE_VERTEX_MALFORMED);
    assert(ece_quest_face_replace_body(body,strlen(body),906,1,&merged,&n)==ECE_VERTEX_MALFORMED);
    const char custom[]="version,2,902,1.5,905,0,905,0.10";
    assert(ece_quest_face_read(custom,strlen(custom),&proportions)==ECE_VERTEX_OK && !proportions.body.present);
    assert(ece_quest_face_replace_body(custom,strlen(custom),902,10,&merged,&n)==ECE_VERTEX_UNSUPPORTED);
    assert(ece_quest_face_replace_body(custom,strlen(custom),905,10,&merged,&n)==ECE_VERTEX_UNSUPPORTED);
    assert(ece_quest_face_replace_hair(custom,strlen(custom),3,&merged,&n)==ECE_VERTEX_OK);
    assert(!strcmp(merged,"version,2,902,1.5,905,0,905,0.10,-46,3"));
    free(merged); merged=NULL; n=123;
    next.offset[888] = (EceVertexOffset){true, 0,0,0};
    assert(ece_quest_face_replace_vertices(source, strlen(source), &next, &merged, &n) == ECE_VERTEX_MALFORMED);
    assert(!merged && n == 123);
    const char *bad[] = {"version,2,1,", "version,2,800,0,-800,996,-10001,1,-10001,0",
        "version,2,-46,4294967296", "version,2,-46,-2147483649", "version,2,-46,0,-46,1", "version,2,99998, 0,1,2",
        "version,2,1,2,", "version,2,800,0,-800,996,-10888,4", "version,2,1,NaN",
        "Intro.bik", "Nord,version,2,1,0", "version,20,2,0"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; ++i) {
        assert(ece_quest_face_read(bad[i], strlen(bad[i]), &parsed) != ECE_VERTEX_OK);
        assert(parsed.vertices.offset[887].present);
    }
    const char no_geometry[] = "version,2,46,0,-46,16777215";
    assert(ece_quest_face_read(no_geometry, strlen(no_geometry), &parsed) == ECE_VERTEX_OK);
    assert(parsed.has_hair && parsed.hair_rgb == 0xFFFFFF && !parsed.vertices.vertex_num && !parsed.limited_menu);
    char large[ECE_QUEST_FACE_LIMIT + 2];
    const char prefix[] = "version,2,800,0,-800,996,45,0.";
    memcpy(large, prefix, sizeof prefix - 1);
    memset(large + sizeof prefix - 1, '1', sizeof large - sizeof prefix + 1);
    assert(ece_quest_face_read(large, ECE_QUEST_FACE_LIMIT, &parsed) == ECE_VERTEX_OK);
    assert(ece_quest_face_read(large, ECE_QUEST_FACE_LIMIT + 1, &parsed) == ECE_VERTEX_TOO_LARGE);
    next.offset[888].present = false;
    assert(ece_quest_face_replace_vertices(large, ECE_QUEST_FACE_LIMIT, &next, &merged, &n) == ECE_VERTEX_TOO_LARGE);
    assert(ece_quest_face_replace_hair(large,ECE_QUEST_FACE_LIMIT,3,&merged,&n)==ECE_VERTEX_TOO_LARGE);
    assert(!merged && n == 123);
    return 0;
}
