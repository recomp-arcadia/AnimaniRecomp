#ifndef _WIN32
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dbghelp.h>
#else
#include <signal.h>
#endif

#include <xbox/xboxrecomp.h>

#include "config.h"
#include "nv2a_d3d11_backend.h"
#include "paths.h"

#define ANIMANI_TITLE       "Animaniacs: The Great Edgar Hunt"
#define ANIMANI_TITLE_ID    0x494F0003u
#define ANIMANI_ENTRY_POINT 0x0010A26Au

/* Register state owned by xbox_memory_layout.c (RECOMP_TLS must match). */
extern RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_esp;
extern RECOMP_TLS uint32_t g_ebx, g_esi, g_edi;
extern ptrdiff_t g_xbox_mem_offset;

/* Generated dispatch & entry symbols from build/gen/. */
typedef void (*recomp_func_t)(void);
extern int recomp_dispatch_init(void);
extern recomp_func_t recomp_lookup(uint32_t xbox_va);
extern void xbe_entry_point(void);

typedef struct MCPXAPUState MCPXAPUState;
extern MCPXAPUState *mcpx_apu_init_standalone(uint8_t *ram_ptr);
extern MCPXAPUState *g_apu_state;
extern void xbox_OhciInit(void);

static bool load_xbe_file(const char *path, void **out_data, size_t *out_size)
{
    FILE *f = fopen(path, "rb");
    long size;
    void *data;

    if (!f) {
        fprintf(stderr, "Cannot open XBE: %s\n", path);
        return false;
    }

    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return false;
    }
    size = ftell(f);
    if (size <= 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return false;
    }

    data = malloc((size_t)size);
    if (!data) {
        fclose(f);
        return false;
    }

    if (fread(data, 1, (size_t)size, f) != (size_t)size) {
        free(data);
        fclose(f);
        return false;
    }

    fclose(f);
    *out_data = data;
    *out_size = (size_t)size;
    return true;
}

#ifdef _WIN32

static void print_guest_context(void *rip)
{
    char buf[sizeof(SYMBOL_INFO) + 256];
    SYMBOL_INFO *sym = (SYMBOL_INFO *)buf;
    DWORD64 disp = 0;

    memset(buf, 0, sizeof(buf));
    sym->SizeOfStruct = sizeof(SYMBOL_INFO);
    sym->MaxNameLen = 255;
    if (SymFromAddr(GetCurrentProcess(), (DWORD64)(uintptr_t)rip, &disp, sym)) {
        fprintf(stderr, "  in %s+0x%llX\n",
                sym->Name, (unsigned long long)disp);
    }

    if (g_xbox_mem_offset && g_esp) {
        const uint32_t *sp =
            (const uint32_t *)((uintptr_t)g_xbox_mem_offset + g_esp);
        int shown = 0;
        fprintf(stderr, "  guest stack (return addresses, innermost first):\n");
        for (int i = 0; i < 256 && shown < 24; i++) {
            uint32_t v = sp[i];
            if (v > g_xbox_code_lo && v < g_xbox_code_hi) {
                fprintf(stderr, "    [esp+%-4d] 0x%08X\n", i * 4, v);
                shown++;
            }
        }
        if (!shown)
            fprintf(stderr, "    (no return addresses in range)\n");
    }
}

static LONG CALLBACK veh_handler(PEXCEPTION_POINTERS ep)
{
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
        uintptr_t fault_addr = ep->ExceptionRecord->ExceptionInformation[1];

        if (xbox_VehMmioFault(ep))
            return EXCEPTION_CONTINUE_EXECUTION;

        fprintf(stderr,
                "[CRASH] Access violation at RIP=0x%llX, fault addr=0x%llX (%s)\n",
                (unsigned long long)ep->ContextRecord->Rip,
                (unsigned long long)fault_addr,
                ep->ExceptionRecord->ExceptionInformation[0] ? "write" : "read");
        fprintf(stderr,
                "  Xbox regs: eax=0x%08X ecx=0x%08X edx=0x%08X esp=0x%08X\n",
                g_eax, g_ecx, g_edx, g_esp);
        fprintf(stderr,
                "  Xbox regs: ebx=0x%08X esi=0x%08X edi=0x%08X\n",
                g_ebx, g_esi, g_edi);
        fprintf(stderr, "  Xbox VA of fault: 0x%08X\n",
                (uint32_t)(fault_addr - (uintptr_t)g_xbox_mem_offset));
        print_guest_context((void *)(uintptr_t)ep->ContextRecord->Rip);
        fflush(stderr);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static void install_crash_handler(void)
{
    SymSetOptions(SYMOPT_DEFERRED_LOADS | SYMOPT_UNDNAME);
    SymInitialize(GetCurrentProcess(), NULL, TRUE);
    AddVectoredExceptionHandler(1, veh_handler);
}

#else

static void posix_fault_handler(int sig, siginfo_t *si, void *uc)
{
    uintptr_t fault_addr = si ? (uintptr_t)si->si_addr : 0;
    if (xbox_PosixMmioFault(uc, fault_addr))
        return;

    fprintf(stderr,
            "[CRASH] Signal %d at fault addr=0x%llX (Xbox VA=0x%08X)\n",
            sig, (unsigned long long)fault_addr,
            (uint32_t)(fault_addr - (uintptr_t)g_xbox_mem_offset));
    fprintf(stderr,
            "  Xbox regs: eax=0x%08X ecx=0x%08X edx=0x%08X esp=0x%08X\n",
            g_eax, g_ecx, g_edx, g_esp);
    fprintf(stderr,
            "  Xbox regs: ebx=0x%08X esi=0x%08X edi=0x%08X\n",
            g_ebx, g_esi, g_edi);
    fflush(stderr);
    _exit(128 + sig);
}

static void install_crash_handler(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = posix_fault_handler;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
}

#endif

int main(int argc, char **argv)
{
    const char *cli_game_dir = NULL;
    const char *cli_save_dir = NULL;
    const char *cli_cfg_path = NULL;
    bool verbose = false;
    char save_dir[1024];
    char cfg_path[1024];
    char log_path[1024];
    char game_dir[1024];
    char xbe_path[1024];
    AnimaniConfig cfg;
    void *xbe_data = NULL;
    size_t xbe_size = 0;

    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);

    {
        const char *venv = getenv("ANIMANI_VERBOSE");
        if (venv && venv[0] != '\0' && strcmp(venv, "0") != 0)
            verbose = true;
    }

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--game-dir") == 0 && i + 1 < argc) {
            cli_game_dir = argv[++i];
        } else if (strcmp(argv[i], "--save-dir") == 0 && i + 1 < argc) {
            cli_save_dir = argv[++i];
        } else if (strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            cli_cfg_path = argv[++i];
        } else if (strcmp(argv[i], "--verbose") == 0) {
            verbose = true;
        }
    }

    if (!animani_resolve_save_dir(cli_save_dir, save_dir, sizeof(save_dir))) {
        fprintf(stderr, "Failed to resolve writable save directory.\n");
        return 1;
    }

    if (cli_cfg_path) {
        snprintf(cfg_path, sizeof(cfg_path), "%s", cli_cfg_path);
    } else {
        snprintf(cfg_path, sizeof(cfg_path), "%s/settings.ini", save_dir);
    }

    animani_config_load(cfg_path, &cfg);

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--fullscreen") == 0)
            cfg.display_mode = ANIMANI_DISPLAY_FULLSCREEN;
        else if (strcmp(argv[i], "--borderless") == 0)
            cfg.display_mode = ANIMANI_DISPLAY_BORDERLESS;
        else if (strcmp(argv[i], "--windowed") == 0)
            cfg.display_mode = ANIMANI_DISPLAY_WINDOWED;
        else if (strcmp(argv[i], "--no-vsync") == 0)
            cfg.vsync = false;
        else if (strcmp(argv[i], "--mute") == 0)
            cfg.audio_enabled = false;
    }

    animani_config_apply_env(&cfg);

    animani_resolve_game_dir(cli_game_dir, cfg.game_dir,
                             game_dir, sizeof(game_dir));
    if (!animani_find_file_ci(game_dir, "default.xbe",
                              xbe_path, sizeof(xbe_path))) {
        fprintf(stderr,
                "Failed to locate default.xbe in '%s'.\n"
                "Pass --game-dir <dir> or set [paths] game_dir in %s.\n",
                game_dir, cfg_path);
        return 1;
    }

    printf("=== %s (TitleID 0x%08X) ===\n", ANIMANI_TITLE, ANIMANI_TITLE_ID);
    printf("Game dir: %s\n", game_dir);
    printf("Save dir: %s\n", save_dir);
    printf("Config:   %s (%dx%d, vsync=%s)\n",
           cfg_path, cfg.width, cfg.height, cfg.vsync ? "on" : "off");
    if (!verbose) {
        snprintf(log_path, sizeof(log_path), "%s/runtime.log", save_dir);
        if (freopen(log_path, "w", stderr)) {
            setvbuf(stderr, NULL, _IONBF, 0);
            printf("Runtime log: %s (use --verbose for console logs)\n", log_path);
        }
    }

    install_crash_handler();

    if (!load_xbe_file(xbe_path, &xbe_data, &xbe_size))
        return 1;
    printf("XBE loaded: %zu bytes\n", xbe_size);

    if (!xbox_MemoryLayoutInit(xbe_data, xbe_size)) {
        fprintf(stderr, "Failed to initialize Xbox memory layout.\n");
        free(xbe_data);
        return 1;
    }
    g_xbox_mem_offset = xbox_GetMemoryOffset();
    xbox_Nv2aMirrorFence(0x0015A388u, 0x2Cu, 0x30u);
    xbox_InputInit();
    xbox_OhciInit();

    if (getenv("RECOMP_AC97_READY")) {
        g_apu_state = mcpx_apu_init_standalone((uint8_t *)xbox_GetMemoryBase());
        fprintf(stderr, "[BOOT] emulated APU %s\n",
                g_apu_state ? "up" : "FAILED");
    }

    xbox_kernel_init();
    xbox_path_init(game_dir, save_dir);
    animani_d3d11_backend_register(&cfg);
    xbox_kernel_bridge_init();

    g_esp = XBOX_STACK_TOP;

    if (!recomp_dispatch_init()) {
        fprintf(stderr,
                "[BOOT] flat dispatch unavailable; falling back to binary search\n");
    }
    xbox_WatchdogStart();

    printf("Entering guest code at 0x%08X...\n", ANIMANI_ENTRY_POINT);
    fflush(stdout);

    {
        recomp_func_t entry = recomp_lookup(ANIMANI_ENTRY_POINT);
        if (entry)
            entry();
        else
            xbe_entry_point();
    }

    printf("Guest exited cleanly.\n");
    animani_d3d11_backend_shutdown();
    xbox_kernel_shutdown();
    xbox_MemoryLayoutShutdown();
    free(xbe_data);
    return 0;
}
