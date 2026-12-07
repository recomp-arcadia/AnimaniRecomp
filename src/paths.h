#ifndef ANIMANI_PATHS_H
#define ANIMANI_PATHS_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Resolve the directory containing the running executable.
 * On Linux, honours APPDIR if set (never APPIMAGE or hardcoded /tmp/.mount_*),
 * falling back to /proc/self/exe.
 */
bool animani_get_exe_dir(char *out, size_t out_size);

/**
 * Recursively create a directory (and any missing parents).
 */
bool animani_mkdir_p(const char *path);

/**
 * Resolve a relative path under base_dir case-insensitively on POSIX
 * (direct path check on Windows). Writes the resolved host path to out.
 */
bool animani_find_file_ci(const char *base_dir, const char *rel_path,
                          char *out, size_t out_size);

/**
 * Resolve the writable save/config directory:
 *   1. cli_dir (if non-NULL/non-empty)
 *   2. RECOMP_SAVE_DIR environment variable
 *   3. Windows: %LOCALAPPDATA%\AnimaniRecomp; POSIX: $XDG_DATA_HOME/AnimaniRecomp
 *      or $HOME/.local/share/AnimaniRecomp
 *   4. Fallback: <exe_dir>/saves
 */
bool animani_resolve_save_dir(const char *cli_dir, char *out, size_t out_size);

/**
 * Resolve the game data directory containing default.xbe:
 *   1. cli_dir, 2. cfg_dir, 3. <exe_dir>/game_files,
 *   4. <exe_dir>/../game_files, 5. <exe_dir>/../../local_work/game_files,
 *   6. <exe_dir>/../../../local_work/game_files, 7. <exe_dir>
 */
bool animani_resolve_game_dir(const char *cli_dir, const char *cfg_dir,
                              char *out, size_t out_size);

#ifdef __cplusplus
}
#endif

#endif /* ANIMANI_PATHS_H */
