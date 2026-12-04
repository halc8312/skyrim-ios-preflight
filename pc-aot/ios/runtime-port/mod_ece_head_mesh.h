/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { ECE_HEAD_EXPORT_PARTS=32, ECE_HEAD_EXPORT_PATH=260, ECE_HEAD_EXPORT_LABEL=256,
       ECE_HEAD_EXPORT_LIMIT=32*1024*1024 };
typedef struct {
    char model[ECE_HEAD_EXPORT_PATH], name[ECE_HEAD_EXPORT_LABEL];
    bool is_face;
    unsigned vertices,triangles;
    float local[13]; /* NiMatrix3, NiPoint3 translation, uniform scale. */
    float *xyz,*normals; /* normals, then optional binormal and tangent arrays */
    unsigned normal_arrays,tint_kind;
    float tint[3];
    bool has_textures;
    char textures[9][ECE_HEAD_EXPORT_PATH];
    uint16_t *indices;
} EceHeadExportShape;
typedef struct {
    unsigned count;
    EceHeadExportShape shapes[ECE_HEAD_EXPORT_PARTS];
} EceHeadExportMesh;
/* Reader gives ownership of the winning unmodified model to the caller (free). */
typedef int (*EceHeadExportRead)(void *context,const char *model,uint8_t **bytes,size_t *length);
int skyrim_ece_encode_head_nif(const EceHeadExportMesh *mesh,EceHeadExportRead read,void *context,
                               uint8_t **result,size_t *size);
void skyrim_ece_free_head_mesh(EceHeadExportMesh *mesh);
#ifdef __cplusplus
}
#endif
