#ifndef _WIN32
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include "paths.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#define PATH_SEP '\\'
#else
#include <dirent.h>
#include <errno.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#define PATH_SEP '/'
#endif

static void strip_trailing_seps(char *path)
{
    size_t len = strlen(path);
    while (len > 1 && (path[len - 1] == '/' || path[len - 1] == '\\')) {
#ifdef _WIN32
        if (len == 3 && path[1] == ':')
            break;
#endif
        path[--len] = '\0';
    }
}

static bool dir_exists(const char *path)
{
    if (!path || !path[0])
        return false;
#ifdef _WIN32
    DWORD attr = GetFileAttributesA(path);
    return (attr != INVALID_FILE_ATTRIBUTES) &&
           ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0);
#else
    struct stat st;
    return (stat(path, &st) == 0) && S_ISDIR(st.st_mode);
#endif
}

static bool file_exists(const char *path)
{
    if (!path || !path[0])
        return false;
#ifdef _WIN32
    DWORD attr = GetFileAttributesA(path);
    return (attr != INVALID_FILE_ATTRIBUTES) &&
           ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0);
#else
    struct stat st;
    return (stat(path, &st) == 0) && S_ISREG(st.st_mode);
#endif
}

bool animani_get_exe_dir(char *out, size_t out_size)
{
    if (!out || out_size == 0)
        return false;

#ifdef _WIN32
    char buf[1024];
    DWORD len = GetModuleFileNameA(NULL, buf, (DWORD)sizeof(buf));
    if (len == 0 || len >= sizeof(buf))
        return false;
    buf[len] = '\0';
    char *slash = strrchr(buf, '\\');
    char *fslash = strrchr(buf, '/');
    if (fslash && (!slash || fslash > slash))
        slash = fslash;
    if (slash)
        *slash = '\0';
    snprintf(out, out_size, "%s", buf);
    strip_trailing_seps(out);
    return true;
#else
    const char *appdir = getenv("APPDIR");
    if (appdir && appdir[0] != '\0') {
        snprintf(out, out_size, "%s", appdir);
        strip_trailing_seps(out);
        return true;
    }

    char buf[1024];
    ssize_t len = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (len <= 0 || (size_t)len >= sizeof(buf))
        return false;
    buf[len] = '\0';
    char *slash = strrchr(buf, '/');
    if (slash) {
        if (slash == buf)
            slash[1] = '\0';
        else
            *slash = '\0';
    }
    snprintf(out, out_size, "%s", buf);
    strip_trailing_seps(out);
    return true;
#endif
}

bool animani_mkdir_p(const char *path)
{
    char tmp[1024];
    size_t len;

    if (!path || !path[0])
        return false;

    len = strlen(path);
    if (len >= sizeof(tmp))
        return false;
    memcpy(tmp, path, len + 1);
    strip_trailing_seps(tmp);

    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/' || *p == '\\') {
            char saved = *p;
            *p = '\0';
#ifdef _WIN32
            if (tmp[0] && !(strlen(tmp) == 2 && tmp[1] == ':')) {
                if (!dir_exists(tmp))
                    _mkdir(tmp);
            }
#else
            if (tmp[0] && mkdir(tmp, 0755) != 0 && errno != EEXIST) {
                *p = saved;
                return false;
            }
#endif
            *p = saved;
        }
    }

#ifdef _WIN32
    if (!dir_exists(tmp) && _mkdir(tmp) != 0)
        return false;
#else
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST)
        return false;
#endif
    return true;
}

bool animani_find_file_ci(const char *base_dir, const char *rel_path,
                          char *out, size_t out_size)
{
    if (!base_dir || !rel_path || !out || out_size == 0)
        return false;

#ifdef _WIN32
    char rel_win[512];
    size_t i;
    snprintf(rel_win, sizeof(rel_win), "%s", rel_path);
    for (i = 0; rel_win[i]; i++) {
        if (rel_win[i] == '/')
            rel_win[i] = '\\';
    }
    snprintf(out, out_size, "%s\\%s", base_dir, rel_win);
    return file_exists(out);
#else
    char current[1024];
    char rel_buf[512];
    snprintf(current, sizeof(current), "%s", base_dir);
    strip_trailing_seps(current);
    snprintf(rel_buf, sizeof(rel_buf), "%s", rel_path);

    char *p = rel_buf;
    while (*p) {
        while (*p == '/' || *p == '\\')
            p++;
        if (!*p)
            break;

        char *sep = p;
        while (*sep && *sep != '/' && *sep != '\\')
            sep++;
        char saved = *sep;
        *sep = '\0';

        DIR *d = opendir(current);
        if (!d)
            return false;

        char matched[256];
        bool found = false;
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (strcmp(ent->d_name, p) == 0) {
                snprintf(matched, sizeof(matched), "%s", ent->d_name);
                found = true;
                break;
            }
            if (!found && strcasecmp(ent->d_name, p) == 0) {
                snprintf(matched, sizeof(matched), "%s", ent->d_name);
                found = true;
            }
        }
        closedir(d);

        if (!found)
            return false;

        size_t cur_len = strlen(current);
        size_t m_len = strlen(matched);
        if (cur_len + 1 + m_len + 1 > sizeof(current))
            return false;
        current[cur_len] = '/';
        memcpy(current + cur_len + 1, matched, m_len + 1);

        *sep = saved;
        p = sep;
    }

    snprintf(out, out_size, "%s", current);
    return file_exists(out);
#endif
}

bool animani_resolve_save_dir(const char *cli_dir, char *out, size_t out_size)
{
    if (!out || out_size == 0)
        return false;

    if (cli_dir && cli_dir[0]) {
        snprintf(out, out_size, "%s", cli_dir);
        strip_trailing_seps(out);
        return animani_mkdir_p(out);
    }

    const char *env_save = getenv("RECOMP_SAVE_DIR");
    if (env_save && env_save[0]) {
        snprintf(out, out_size, "%s", env_save);
        strip_trailing_seps(out);
        return animani_mkdir_p(out);
    }

#ifdef _WIN32
    const char *local_app = getenv("LOCALAPPDATA");
    if (local_app && local_app[0]) {
        snprintf(out, out_size, "%s\\AnimaniRecomp", local_app);
        return animani_mkdir_p(out);
    }
#else
    const char *xdg = getenv("XDG_DATA_HOME");
    if (xdg && xdg[0]) {
        snprintf(out, out_size, "%s/AnimaniRecomp", xdg);
        return animani_mkdir_p(out);
    }
    const char *home = getenv("HOME");
    if (home && home[0]) {
        snprintf(out, out_size, "%s/.local/share/AnimaniRecomp", home);
        return animani_mkdir_p(out);
    }
#endif

    char exe_dir[1024];
    if (animani_get_exe_dir(exe_dir, sizeof(exe_dir))) {
        snprintf(out, out_size, "%s%csaves", exe_dir, PATH_SEP);
        return animani_mkdir_p(out);
    }

    snprintf(out, out_size, ".%csaves", PATH_SEP);
    return animani_mkdir_p(out);
}

bool animani_resolve_game_dir(const char *cli_dir, const char *cfg_dir,
                              char *out, size_t out_size)
{
    char exe_dir[1024];
    char candidates[7][1024];
    int count = 0;

    if (!out || out_size == 0)
        return false;

    if (cli_dir && cli_dir[0])
        snprintf(candidates[count++], sizeof(candidates[0]), "%s", cli_dir);
    if (cfg_dir && cfg_dir[0])
        snprintf(candidates[count++], sizeof(candidates[0]), "%s", cfg_dir);

    if (animani_get_exe_dir(exe_dir, sizeof(exe_dir))) {
        snprintf(candidates[count++], sizeof(candidates[0]),
                 "%s%cgame_files", exe_dir, PATH_SEP);
        snprintf(candidates[count++], sizeof(candidates[0]),
                 "%s%c..%cgame_files", exe_dir, PATH_SEP, PATH_SEP);
        snprintf(candidates[count++], sizeof(candidates[0]),
                 "%s%c..%c..%clocal_work%cgame_files",
                 exe_dir, PATH_SEP, PATH_SEP, PATH_SEP, PATH_SEP);
        snprintf(candidates[count++], sizeof(candidates[0]),
                 "%s%c..%c..%c..%clocal_work%cgame_files",
                 exe_dir, PATH_SEP, PATH_SEP, PATH_SEP, PATH_SEP, PATH_SEP);
        snprintf(candidates[count++], sizeof(candidates[0]), "%s", exe_dir);
    } else {
        snprintf(candidates[count++], sizeof(candidates[0]), ".");
    }

    for (int i = 0; i < count; i++) {
        char probe[1024];
        strip_trailing_seps(candidates[i]);
        if (dir_exists(candidates[i]) &&
            animani_find_file_ci(candidates[i], "default.xbe",
                                 probe, sizeof(probe))) {
            snprintf(out, out_size, "%s", candidates[i]);
            return true;
        }
    }

    for (int i = 0; i < count; i++) {
        if (dir_exists(candidates[i])) {
            snprintf(out, out_size, "%s", candidates[i]);
            return true;
        }
    }

    snprintf(out, out_size, ".");
    return false;
}
