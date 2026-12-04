/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdint.h>
#include <stdbool.h>
/* Journal reads a copy. The game thread authenticates the same character,
 * root, sex, save scope and plugin settings before accepting an edit. */
typedef struct {
    uint64_t generation;
    uint32_t actor, race, root;
    unsigned sex, options;
    uint16_t supported;
    int values[14]; /* slider 902..915, in signed hundredths */
} SkyrimEceBodyView;
SkyrimEceBodyView skyrim_ece_body_view(void);
bool skyrim_ece_body_request(SkyrimEceBodyView seen, unsigned id, int hundredths);
enum { SKYRIM_ECE_BODY_OPTION_CAPACITY=224 };
int skyrim_ece_body_text_fd(const char *language);
bool skyrim_ece_body_option(SkyrimEceBodyView seen,unsigned index,unsigned *id,const char **label,unsigned *group);
bool skyrim_ece_body_range(SkyrimEceBodyView seen,unsigned id,int *minimum,int *maximum);
bool skyrim_ece_body_value(SkyrimEceBodyView seen,unsigned id,int *value);
int skyrim_ece_body_result(void);
