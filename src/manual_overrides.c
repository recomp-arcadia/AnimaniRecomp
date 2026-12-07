#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

/* Owned by xbox_kernel (src/kernel/xbox_memory_layout.c). */
extern volatile uint32_t g_icall_trace[16];
extern volatile uint32_t g_icall_trace_idx;
extern volatile uint64_t g_icall_count;

typedef void (*recomp_func_t)(void);

recomp_func_t recomp_lookup_manual(uint32_t xbox_va)
{
    (void)xbox_va;
    return (recomp_func_t)0;
}

void recomp_icall_fail_log(uint32_t va)
{
    fprintf(stderr, "[ICALL] Failed to resolve VA 0x%08X (total calls: %llu)\n",
            va, (unsigned long long)g_icall_count);
    fprintf(stderr, "  Recent ICALL targets:\n");
    for (int i = 0; i < 16; i++) {
        uint32_t idx = (g_icall_trace_idx - 16u + (uint32_t)i) & 15u;
        if (g_icall_trace[idx] != 0u)
            fprintf(stderr, "    [%2d] 0x%08X\n", i, g_icall_trace[idx]);
    }
    fflush(stderr);
}

void recomp_icall_not_code_log(uint32_t va)
{
    enum { SLOTS = 16 };
    static uint32_t seen[SLOTS];
    static uint64_t hits[SLOTS];
    static int count = 0;
    int i;

    for (i = 0; i < count; i++) {
        if (seen[i] == va)
            break;
    }
    if (i == count) {
        if (count == SLOTS)
            return;
        seen[count] = va;
        hits[count] = 0;
        count++;
    }
    hits[i]++;

    {
        uint64_t n = hits[i];
        while (n >= 10 && n % 10 == 0)
            n /= 10;
        if (n != 1)
            return;
    }

    fprintf(stderr,
            "[ICALL] target 0x%08X is not code -- skipped %llu time(s) "
            "(at call #%llu)\n",
            va, (unsigned long long)hits[i], (unsigned long long)g_icall_count);
    fflush(stderr);
}

void recomp_unimpl(const char *text, uint32_t va)
{
    static int printed = 0;
    const char *trap = getenv("RECOMP_UNIMPL_TRAP");
    int stop = (trap && *trap && *trap != '0');

    if (printed < 50 || stop) {
        printed++;
        fprintf(stderr,
                "[UNIMPL] untranslated instruction REACHED: `%s` at 0x%08X\n",
                text, va);
        fflush(stderr);
    }
    if (stop)
        abort();
}
