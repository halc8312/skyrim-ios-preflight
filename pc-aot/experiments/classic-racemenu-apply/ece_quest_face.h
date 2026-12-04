/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "ece_slot_vertices.h"

/* ECE 1.59 stores eleven Papyrus strings of up to 4,000 ASCII characters.
 * The caller supplies the reassembled event body, without a display race
 * prefix. A race name alone cannot identify the player or a model. */
enum { ECE_QUEST_FACE_LIMIT = 44000 };
enum { ECE_BODY_FIRST_ID = 902, ECE_BODY_LAST_ID = 915, ECE_BODY_SLOTS = ECE_BODY_LAST_ID - ECE_BODY_FIRST_ID + 1 };
enum { ECE_BODY_EXTRA = 171 };
typedef struct {
    float value[ECE_BODY_EXTRA];
    uint8_t state[ECE_BODY_EXTRA];
    unsigned count;
} EceExtraBody;
int ece_body_extra_index(unsigned id);
typedef struct {
    EceExtraBody extra;
    uint16_t present, unsupported;
    float delta[ECE_BODY_SLOTS];
} EceBodySliders;
enum { ECE_NAMED_COUNT = 106 };
typedef struct {
    bool limited;
    float value[ECE_NAMED_COUNT];
    uint8_t state[ECE_NAMED_COUNT]; /* 0 absent, 1 supported, 2 ambiguous or out of range. */
} EceNamedSliders;
unsigned ece_named_id(unsigned index);
int ece_named_index(unsigned id);
/* Slider positions are deltas from the authored neutral transform. Return
 * the absolute limit in hundredths, or zero for a different slider type. */
int ece_body_limit(unsigned id);
typedef struct {
    EceSlotVertices vertices;
    EceBodySliders body;
    EceNamedSliders named;
    bool has_hair, limited_menu;
    uint32_t hair_rgb;
} EceQuestFace;

EceVertexStatus ece_quest_face_read(const char *data, size_t length, EceQuestFace *out);
EceVertexStatus ece_quest_face_replace_hair(const char *data, size_t length, uint32_t rgb,
                                           char **output, size_t *output_length);
EceVertexStatus ece_quest_face_replace_body_scaled(const char *data,size_t length,unsigned id,int hundredths,
                                                  unsigned factor,char **out,size_t *out_size);
EceVertexStatus ece_quest_face_replace_body(const char *data, size_t length, unsigned id, int hundredths,
                                           char **output, size_t *output_length);
EceVertexStatus ece_quest_face_replace_named_scaled(const char *data,size_t length,unsigned id,int hundredths,
                                                   unsigned factor,char **output,size_t *output_length);
EceVertexStatus ece_quest_face_replace_named(const char *data, size_t length, unsigned id, int hundredths,
                                            char **output, size_t *output_length);

/* Replace only per-vertex displacements in an existing, complete quest
 * message. All other row bytes, including the current picker and private
 * sliders, survive. Refuses unknown topology and the quest's size ceiling.
 * On success caller owns *output (NUL-terminated); on failure untouched. */
EceVertexStatus ece_quest_face_replace_vertices(const char *data, size_t length,
                                               const EceSlotVertices *replacement,
                                               char **output, size_t *output_length);
