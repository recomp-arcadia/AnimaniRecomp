#ifndef _WIN32
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include "config.h"
#include "nv2a_d3d11_backend.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *trim_ws(char *s)
{
    size_t len;
    while (*s && isspace((unsigned char)*s))
        s++;
    len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1]))
        s[--len] = '\0';
    return s;
}

static int ci_cmp(const char *a, const char *b)
{
    while (*a && *b) {
        int ca = tolower((unsigned char)*a);
        int cb = tolower((unsigned char)*b);
        if (ca != cb)
            return ca - cb;
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

static bool parse_bool(const char *val, bool fallback)
{
    if (!val || !val[0])
        return fallback;
    if (ci_cmp(val, "1") == 0 || ci_cmp(val, "true") == 0 ||
        ci_cmp(val, "yes") == 0 || ci_cmp(val, "on") == 0)
        return true;
    if (ci_cmp(val, "0") == 0 || ci_cmp(val, "false") == 0 ||
        ci_cmp(val, "no") == 0 || ci_cmp(val, "off") == 0)
        return false;
    return fallback;
}

static void set_env_if_unset(const char *name, const char *value)
{
    const char *cur = getenv(name);
    if (cur && cur[0] != '\0')
        return;
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 0);
#endif
}

void animani_config_defaults(AnimaniConfig *cfg)
{
    if (!cfg)
        return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->width = 1280;
    cfg->height = 720;
    cfg->display_mode = ANIMANI_DISPLAY_WINDOWED;
    cfg->vsync = true;
    cfg->audio_enabled = true;
    cfg->audio_volume = 100;
    cfg->game_dir[0] = '\0';
}

static const char *display_mode_str(AnimaniDisplayMode mode)
{
    switch (mode) {
    case ANIMANI_DISPLAY_BORDERLESS:
        return "borderless";
    case ANIMANI_DISPLAY_FULLSCREEN:
        return "fullscreen";
    case ANIMANI_DISPLAY_WINDOWED:
    default:
        return "windowed";
    }
}

bool animani_config_load(const char *path, AnimaniConfig *cfg)
{
    FILE *f;
    char line[1024];
    char section[64] = "";

    if (!path || !cfg)
        return false;

    animani_config_defaults(cfg);

    f = fopen(path, "r");
    if (!f)
        return animani_config_save(path, cfg);

    while (fgets(line, (int)sizeof(line), f)) {
        char *s = trim_ws(line);
        if (s[0] == '\0' || s[0] == '#' || s[0] == ';')
            continue;

        if (s[0] == '[') {
            char *end = strchr(s, ']');
            if (end) {
                *end = '\0';
                snprintf(section, sizeof(section), "%s", trim_ws(s + 1));
            }
            continue;
        }

        char *eq = strchr(s, '=');
        if (!eq)
            continue;
        *eq = '\0';
        char *key = trim_ws(s);
        char *val = trim_ws(eq + 1);

        if (ci_cmp(section, "video") == 0) {
            if (ci_cmp(key, "width") == 0) {
                int w = atoi(val);
                if (w >= 320 && w <= 7680)
                    cfg->width = w;
            } else if (ci_cmp(key, "height") == 0) {
                int h = atoi(val);
                if (h >= 240 && h <= 4320)
                    cfg->height = h;
            } else if (ci_cmp(key, "display_mode") == 0) {
                if (ci_cmp(val, "fullscreen") == 0)
                    cfg->display_mode = ANIMANI_DISPLAY_FULLSCREEN;
                else if (ci_cmp(val, "borderless") == 0)
                    cfg->display_mode = ANIMANI_DISPLAY_BORDERLESS;
                else
                    cfg->display_mode = ANIMANI_DISPLAY_WINDOWED;
            } else if (ci_cmp(key, "fullscreen") == 0) {
                if (parse_bool(val, false))
                    cfg->display_mode = ANIMANI_DISPLAY_FULLSCREEN;
            } else if (ci_cmp(key, "vsync") == 0) {
                cfg->vsync = parse_bool(val, cfg->vsync);
            }
        } else if (ci_cmp(section, "audio") == 0) {
            if (ci_cmp(key, "enabled") == 0) {
                cfg->audio_enabled = parse_bool(val, cfg->audio_enabled);
            } else if (ci_cmp(key, "volume") == 0) {
                int v = atoi(val);
                if (v < 0)
                    v = 0;
                if (v > 100)
                    v = 100;
                cfg->audio_volume = v;
            }
        } else if (ci_cmp(section, "paths") == 0) {
            if (ci_cmp(key, "game_dir") == 0) {
                snprintf(cfg->game_dir, sizeof(cfg->game_dir), "%s", val);
            }
        }
    }

    fclose(f);
    return true;
}

bool animani_config_save(const char *path, const AnimaniConfig *cfg)
{
    FILE *f;

    if (!path || !cfg)
        return false;

    f = fopen(path, "w");
    if (!f)
        return false;

    fprintf(f, "# AnimaniRecomp Configuration (managed by RecompLauncher / user)\n\n");
    fprintf(f, "[video]\n");
    fprintf(f, "width = %d\n", cfg->width);
    fprintf(f, "height = %d\n", cfg->height);
    fprintf(f, "display_mode = %s\n", display_mode_str(cfg->display_mode));
    fprintf(f, "vsync = %s\n\n", cfg->vsync ? "true" : "false");

    fprintf(f, "[audio]\n");
    fprintf(f, "enabled = %s\n", cfg->audio_enabled ? "true" : "false");
    fprintf(f, "volume = %d\n\n", cfg->audio_volume);

    fprintf(f, "[paths]\n");
    fprintf(f, "game_dir = %s\n", cfg->game_dir);

    fclose(f);
    return true;
}

void animani_config_apply_env(const AnimaniConfig *cfg)
{
    if (!cfg)
        return;

    set_env_if_unset("RECOMP_PRESENT_VSYNC", cfg->vsync ? "1" : "0");

    if (cfg->display_mode == ANIMANI_DISPLAY_FULLSCREEN ||
        cfg->display_mode == ANIMANI_DISPLAY_BORDERLESS) {
        set_env_if_unset("RECOMP_FULLSCREEN", "1");
    }

    if (cfg->height > 0) {
        int scale = cfg->height / 480;
        char scale_buf[16];
        if (scale < 1)
            scale = 1;
        if (scale > 4)
            scale = 4;
        snprintf(scale_buf, sizeof(scale_buf), "%d", scale);
        set_env_if_unset("RECOMP_WINDOW_SCALE", scale_buf);
    }

    if (!cfg->audio_enabled || cfg->audio_volume == 0)
        set_env_if_unset("RECOMP_MUTE", "1");

    set_env_if_unset("RECOMP_PB_EXEC", "1");
    set_env_if_unset("RECOMP_VBLANK", "paced");
    set_env_if_unset("RECOMP_FLIP_PACING", "edge");
    set_env_if_unset("RECOMP_APU_SSL_ADVANCE", "1");
    set_env_if_unset("RECOMP_TITLE_KEVENTS", "1");
    set_env_if_unset("RECOMP_USB", "1");
    set_env_if_unset("RECOMP_KEYBOARD", "1");
    set_env_if_unset("XBOX_LOG_LEVEL", "0");

    if (cfg->audio_enabled)
        set_env_if_unset("RECOMP_AC97_READY", "1");

    if (!animani_d3d11_backend_enabled()) {
        const char *headless = getenv("RECOMP_HEADLESS");
        if (!headless || headless[0] == '\0' || strcmp(headless, "0") == 0) {
            set_env_if_unset("RECOMP_FB_WINDOW", "1");
            set_env_if_unset("RECOMP_D3D_PRESENT", "1");
        }
    }
}
