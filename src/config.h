#ifndef ANIMANI_CONFIG_H
#define ANIMANI_CONFIG_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum AnimaniDisplayMode {
    ANIMANI_DISPLAY_WINDOWED = 0,
    ANIMANI_DISPLAY_BORDERLESS = 1,
    ANIMANI_DISPLAY_FULLSCREEN = 2
} AnimaniDisplayMode;

typedef struct AnimaniConfig {
    int width;
    int height;
    AnimaniDisplayMode display_mode;
    bool vsync;
    bool audio_enabled;
    int audio_volume;
    char game_dir[512];
} AnimaniConfig;

/**
 * Populate cfg with safe cross-platform defaults.
 */
void animani_config_defaults(AnimaniConfig *cfg);

/**
 * Load settings.ini from path. If the file does not exist, writes defaults
 * to path and returns true.
 */
bool animani_config_load(const char *path, AnimaniConfig *cfg);

/**
 * Persist cfg to path in INI format (compatible with RecompLauncher).
 */
bool animani_config_save(const char *path, const AnimaniConfig *cfg);

/**
 * Propagate config fields to xboxrecomp environment variables without
 * overriding variables already explicitly set by the launcher or user.
 */
void animani_config_apply_env(const AnimaniConfig *cfg);

#ifdef __cplusplus
}
#endif

#endif /* ANIMANI_CONFIG_H */
