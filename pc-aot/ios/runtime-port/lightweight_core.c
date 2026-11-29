/* SPDX-License-Identifier: GPL-3.0-only */
#include "lightweight_core.h"

#include <math.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define NA NAN

/* dir -1: the value is capped at the mode's limit (lighter = smaller).
 * dir +1: the value is raised to the mode's floor (lighter = larger).
 * A NaN limit means "leave this key alone in this mode". exe_default is the
 * value the game registers in TESV for the key (read from the executable),
 * used only when neither the ini nor the caller supplies one. */
typedef struct {
    const char *section, *key;
    int dir;
    double light, lighter, maximum, trial, exe_default;
    int exempt;                    /* startup only */
    atomic_int logged_read, changed, logged_write, last_valid, unreadable;
    atomic_uint_least64_t last_bits;
} LightKey;

/* K: mode 4 uses the same limit as mode 3. T: mode 4 only (the trial keys change the
 * game's own render path, so they are kept apart from mode 3). */
#define K(s, k, d, a, b, c, e) { s, k, d, a, b, c, c, e, 0, 0, 0, 0, 0, 0, 0 }
#define T(s, k, d, x, e) { s, k, d, NA, NA, NA, x, e, 0, 0, 0, 0, 0, 0, 0 }
static LightKey table[] = {
    K("Display", "bShadowsOnGrass", -1, 0, 0, 0, 1),
    K("Display", "bTreesReceiveShadows", -1, 0, 0, 0, 0),
    K("Display", "bDrawLandShadows", -1, NA, 0, 0, 0),
    K("Display", "fShadowDistance", -1, 3000, 1500, 1, 2500),
    K("Display", "iShadowMapResolution", -1, 2048, 1024, 256, 1024),
    K("Display", "iShadowFilter", -1, 2, 1, 0, 3),
    K("Display", "iMultiSample", -1, 2, 0, 0, 0),
    K("Display", "iMaxAnisotropy", -1, 4, 2, 1, 8),
    K("Display", "fLightLODStartFade", -1, 1500, 1000, 500, 0),
    K("Display", "iMaxDecalsPerFrame", -1, 10, 5, 0, 10),
    K("Display", "iMaxSkinDecalsPerFrame", -1, 3, 2, 0, 3),
    K("Display", "iTexMipMapSkip", +1, NA, 1, 2, 0),
    K("LOD", "fLODFadeOutMultObjects", -1, 6, 4, 2, 5),
    K("LOD", "fLODFadeOutMultActors", -1, 8, 5, 2, 6),
    K("LOD", "fLODFadeOutMultItems", -1, 4, 3, 1, 3),
    K("Grass", "fGrassStartFadeDistance", -1, 3000, 1500, 0, 0),
    K("Grass", "iMinGrassSize", +1, 40, 60, 80, 20),
    K("Trees", "uiMaxSkinnedTreesToRender", -1, 20, 10, 0, 40),
    K("Water", "iWaterReflectWidth", -1, 512, 256, 128, 512),
    K("Water", "iWaterReflectHeight", -1, 512, 256, 128, 512),
    K("Water", "bReflectLODObjects", -1, 0, 0, 0, 0),
    K("Water", "bReflectLODTrees", -1, 0, 0, 0, 0),
    K("Particles", "iMaxDesired", -1, 500, 250, 100, 750),
    K("Decals", "uMaxDecals", -1, 50, 20, 0, 100),
    K("Decals", "uMaxSkinDecals", -1, 20, 10, 0, 35),
    K("Decals", "uMaxSkinDecalPerActor", -1, 10, 5, 0, 20),
    K("Imagespace", "bDoDepthOfField", -1, NA, 0, 0, 1),
    K("Display", "iShadowMode", -1, NA, NA, 0, 3),
    K("Display", "fInteriorShadowDistance", -1, NA, NA, 1, 3000),
    K("Display", "bFXAAEnabled", -1, NA, NA, 0, 0),
    K("Display", "fMeshLODLevel1FadeDist", -1, NA, NA, 2048, 4096),
    K("Display", "fMeshLODLevel2FadeDist", -1, NA, NA, 1536, 3072),
    K("Display", "fTreesMidLODSwitchDist", -1, NA, NA, 1800, 3600),
    K("Display", "fDecalLOD1", -1, NA, NA, 250, 1000),
    K("Display", "fDecalLOD2", -1, NA, NA, 500, 1500),
    K("Grass", "bAllowCreateGrass", -1, NA, NA, 0, 0),
    K("Trees", "bRenderSkinnedTrees", -1, NA, NA, 0, 1),
    K("Water", "bUseWaterReflections", -1, NA, NA, 0, 1),
    K("Water", "bUseWaterRefractions", -1, NA, NA, 0, 1),
    K("Water", "bUseWaterDisplacements", -1, NA, NA, 0, 1),
    K("Water", "bReflectLODLand", -1, NA, NA, 0, 1),
    K("Imagespace", "bDoRadialBlur", -1, NA, NA, 0, 1),
    K("TerrainManager", "fBlockLevel0Distance", -1, NA, NA, 8000, 20480),
    K("TerrainManager", "fBlockLevel1Distance", -1, NA, NA, 16000, 32768),
    K("TerrainManager", "fBlockMaximumDistance", -1, NA, NA, 50000, 100000),
    K("TerrainManager", "fTreeLoadDistance", -1, NA, NA, 6000, 25000),
    K("Display", "iBlurDeferredShadowMask", -1, 3, 1, 0, 5),
    K("Display", "fShadowLODRange", -1, NA, NA, 100, 200),
    K("Display", "fShadowLODDefaultStartFade", -1, NA, NA, 100, 200),
    K("Water", "uMaxExteriorWaterReflections", -1, NA, 1, 1, 2),
    K("Water", "uMaxInteriorWaterReflections", -1, NA, 2, 1, 4),
    K("Water", "iWaterBlurAmount", -1, NA, NA, 0, 1),
    K("Water", "bUseCubeMapReflections", -1, NA, NA, 0, 1),
    K("Water", "bUseWaterDepth", -1, NA, NA, 0, 1),
    K("Display", "bUseRefractionShader", -1, NA, NA, 0, 1),
    K("Weather", "bPrecipitation", -1, NA, NA, 0, 1),
    K("ScreenSplatter", "bBloodSplatterEnabled", -1, NA, NA, 0, 1),
    K("Display", "fSpecularLODStartFade", -1, NA, 400, 200, 0),
    K("Display", "fEnvMapLOD1", -1, NA, 1000, 500, 1500),
    K("Display", "fEnvMapLOD2", -1, NA, 1200, 800, 1800),
    K("Display", "fEyeEnvMapLOD1", -1, NA, NA, 200, 500),
    K("Display", "fEyeEnvMapLOD2", -1, NA, NA, 400, 800),
    K("Display", "fSkinnedDecalLOD1", -1, NA, NA, 250, 500),
    K("Display", "fSkinnedDecalLOD2", -1, NA, NA, 400, 800),
    K("Display", "fDecalLOD0", -1, NA, NA, 125, 800),
    K("Display", "fMeshLODLevel1FadeTreeDistance", -1, NA, NA, 1600, 2844),
    K("Display", "fMeshLODLevel2FadeTreeDistance", -1, NA, NA, 1200, 2048),
    K("Display", "fLeafAnimDampenDistStart", -1, NA, 2400, 1200, 3600),
    K("Display", "fLeafAnimDampenDistEnd", -1, NA, 3200, 1800, 4600),
    K("Trees", "bEnableTreeAnimations", -1, NA, NA, 0, 1),
    K("Grass", "iGrassCellRadius", -1, NA, NA, 1, 2),
    K("General", "fFlickeringLightDistance", -1, NA, 512, 256, 1024),
    K("Display", "fLightLODRange", -1, NA, NA, 250, 500),
    K("HeadTracking", "iUpdateActorsPerFrame", -1, NA, NA, 3, 10),
    /* Trial keys (mode 4 only): each changes the game's own render path. */
    T("Display", "bDeferredShadows", -1, 0, 1),
    T("Display", "bFloatPointRenderTarget", -1, 0, 1),
    T("Display", "bImageSpaceEffects", -1, 0, 1),
    T("Display", "bSimpleLighting", +1, 1, 0),
    /* Render size: the limit is set at startup from the device's screen (see
     * skyrim_light_set_render_size_cap); NA until then. These two are read by
     * the game from SkyrimPrefs.ini like any other key; nothing is written. */
    K("Display", "iSize W", -1, NA, NA, NA, NA),
    K("Display", "iSize H", -1, NA, NA, NA, NA),
    /* Cells kept loaded around the player (a separate opt-in, see skyrim_light_set_grids): the limit comes
     * from that switch, not from the mode. The buffer has no registered default we trust: never invented. */
    K("General", "uGridsToLoad", -1, NA, NA, NA, 5),
    K("General", "uExterior Cell Buffer", -1, NA, NA, NA, NA),
};
#undef K
#undef T
#define KEYS (sizeof table / sizeof table[0])

static atomic_int mode_value;
static atomic_int size_cap_w, size_cap_h;      /* 0 = none */
static atomic_int grids_value;                 /* 1 = load fewer cells (uGridsToLoad 3, buffer 16), independent of the mode */

void skyrim_light_set_grids(int on) { atomic_store_explicit(&grids_value, on ? 1 : 0, memory_order_relaxed); }
int skyrim_light_grids(void) { return atomic_load_explicit(&grids_value, memory_order_relaxed); }

void skyrim_light_set_render_size_cap(int width, int height) {
    atomic_store_explicit(&size_cap_w, width > 0 && width < 100000 ? width : 0, memory_order_relaxed);
    atomic_store_explicit(&size_cap_h, height > 0 && height < 100000 ? height : 0, memory_order_relaxed);
}

void skyrim_light_set_mode(int mode) {
    atomic_store_explicit(&mode_value, mode >= 1 && mode <= 4 ? mode : 0, memory_order_relaxed);
}
int skyrim_light_mode(void) { return atomic_load_explicit(&mode_value, memory_order_relaxed); }

/* Highest rendering height the mode allows (0 = no limit). */
int skyrim_light_render_height_cap(void) {
    static const int cap[] = {0, 900, 720, 540, 540};
    return cap[skyrim_light_mode()];
}

static double limit_for(const LightKey *k, int mode) {
    if (!strcmp(k->key, "uGridsToLoad")) return skyrim_light_grids() ? 3.0 : NAN;
    if (!strcmp(k->key, "uExterior Cell Buffer")) return skyrim_light_grids() ? 16.0 : NAN;
    if (!strcmp(k->key, "iSize W") || !strcmp(k->key, "iSize H")) {
        const int v = atomic_load_explicit(k->key[6] == 'W' ? &size_cap_w : &size_cap_h, memory_order_relaxed);
        return v > 0 ? (double)v : NAN;
    }
    if (mode <= 0) return NAN;
    return mode == 1 ? k->light : mode == 2 ? k->lighter : mode == 3 ? k->maximum : k->trial;
}

static LightKey *find(const char *section, const char *key) {
    if (!section || !key) return NULL;
    for (size_t i = 0; i < KEYS; ++i)
        if (!strcasecmp(table[i].section, section) && !strcasecmp(table[i].key, key)) return &table[i];
    return NULL;
}

void skyrim_light_exempt(const char *section, const char *key) {
    LightKey *k = find(section, key);
    if (k) k->exempt = 1;
}

static int target_file(const char *file) {
    if (!file) return 0;
    const char *base = file, *p;
    for (p = file; *p; ++p) if (*p == '\\' || *p == '/') base = p + 1;
    return !strcasecmp(base, "SkyrimPrefs.ini") || !strcasecmp(base, "Skyrim.ini");
}

/* The whole text must be one finite number of sane size (optional blanks around). */
static int parse_number(const char *text, double *out) {
    if (!text) return 0;
    while (*text == ' ' || *text == '\t') ++text;
    if (!*text) return 0;
    char *end = NULL;
    double v = strtod(text, &end);
    if (end == text) return 0;
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') ++end;
    if (*end || !isfinite(v) || fabs(v) > 1e9) return 0;
    *out = v;
    return 1;
}

static const char *base_name(const char *file) {
    const char *base = file, *p;
    for (p = file; *p; ++p) if (*p == '\\' || *p == '/') base = p + 1;
    return !strcasecmp(base, "Skyrim.ini") ? "ini" : "prefs";
}

/* Key name for logs: the allowlist takes letters and digits only ("iSize W" -> "iSizeW"). */
static void log_name(const LightKey *k, char *out, size_t size) {
    size_t n = 0;
    for (const char *p = k->key; *p && n + 1 < size; ++p)
        if (*p != ' ') out[n++] = *p;
    out[n] = 0;
}

static void format_value(const LightKey *k, double v, char *buf, size_t size) {
    if (k->key[0] == 'f') snprintf(buf, size, "%.4f", v);
    else snprintf(buf, size, "%d", (int)lround(v));
}

const char *skyrim_light_read(const char *file, const char *section, const char *key,
                              const char *current, const char *fallback, char *buf, size_t size) {
    const int mode = skyrim_light_mode();
    if (!mode && !skyrim_light_grids()) return NULL;
    if (!buf || size < 16 || !target_file(file)) return NULL;
    LightKey *k = find(section, key);
    if (!k || k->exempt) return NULL;
    const double limit = limit_for(k, mode);
    if (isnan(limit)) return NULL;

    double original;
    int from_default = 0;
    if (current) {
        if (!parse_number(current, &original)) { atomic_store_explicit(&k->unreadable, 1, memory_order_relaxed); return NULL; }
    } else if (fallback && *fallback) {
        if (!parse_number(fallback, &original)) { atomic_store_explicit(&k->unreadable, 1, memory_order_relaxed); return NULL; }
        from_default = 1;
    } else {
        original = k->exe_default;
        from_default = 1;
        if (isnan(original)) return NULL;              /* no known default: never invent a value */
    }
    const double lighter = k->dir < 0 ? fmin(original, limit) : fmax(original, limit);
    const int same = fabs(lighter - original) < 1e-9;
    if (!atomic_exchange_explicit(&k->logged_read, 1, memory_order_relaxed)) {
        char to[48], name[40];
        log_name(k, name, sizeof name);
        if (same) snprintf(to, sizeof to, "same");
        else format_value(k, lighter, to, sizeof to);
        fprintf(stderr, "IOS_LIGHT read file=%s section=%s key=%s from=%.4f src=%s to=%s\n", base_name(file), k->section,
                name, original, from_default ? "default" : "ini", to);
    }
    if (same) return NULL;
    format_value(k, lighter, buf, size);
    double stored;
    parse_number(buf, &stored);
    uint64_t bits;
    memcpy(&bits, &stored, sizeof bits);
    atomic_store_explicit(&k->last_bits, bits, memory_order_relaxed);
    atomic_store_explicit(&k->last_valid, 1, memory_order_release);
    atomic_store_explicit(&k->changed, 1, memory_order_relaxed);
    return buf;
}

int skyrim_light_write_is_echo(const char *file, const char *section, const char *key, const char *value) {
    if ((!skyrim_light_mode() && !skyrim_light_grids()) || !target_file(file)) return 0;
    LightKey *k = find(section, key);
    if (!k || !atomic_load_explicit(&k->last_valid, memory_order_acquire)) return 0;
    double written;
    if (!parse_number(value, &written)) return 0;
    uint64_t bits = atomic_load_explicit(&k->last_bits, memory_order_relaxed);
    double handed_out;
    memcpy(&handed_out, &bits, sizeof handed_out);
    if (fabs(written - handed_out) >= 1e-3) return 0;
    if (!atomic_exchange_explicit(&k->logged_write, 1, memory_order_relaxed)) {
        char name[40];
        log_name(k, name, sizeof name);
        fprintf(stderr, "IOS_LIGHT write_kept section=%s key=%s\n", k->section, name);
    }
    return 1;
}

void skyrim_light_log_summary(void) {
    const int mode = skyrim_light_mode();
    unsigned keys = 0, read = 0, changed = 0, exempt = 0;
    char unread[3000];
    size_t used = 0;
    unread[0] = 0;
    for (size_t i = 0; i < KEYS; ++i) {
        const LightKey *k = &table[i];
        if (k->exempt) { ++exempt; continue; }
        if (isnan(limit_for(k, mode))) continue;
        ++keys;
        if (atomic_load_explicit(&k->logged_read, memory_order_relaxed)) ++read;
        else if (used + strlen(k->key) + 2 < sizeof unread) {
            char name[40];
            log_name(k, name, sizeof name);
            used += (size_t)snprintf(unread + used, sizeof unread - used, "%s%s", used ? "," : "", name);
        }
        if (atomic_load_explicit(&k->changed, memory_order_relaxed)) ++changed;
    }
    if (!mode && !skyrim_light_grids()) { keys = read = changed = 0; unread[0] = 0; }
    fprintf(stderr, "IOS_LIGHT summary mode=%d keys=%u read=%u changed=%u exempt=%u unread=%s\n",
            mode, keys, read, changed, exempt, unread);
}
