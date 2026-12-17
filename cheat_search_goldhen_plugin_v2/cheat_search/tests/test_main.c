#include "harness.h"

#include <string.h>

int main(int argc, char **argv)
{
    struct {
        const char *name;
        void (*fn)(void);
    } groups[] = {{"values", test_values}, {"scan", test_scan}, {"cheats", test_cheats}, {"app", test_app}};
    al_install(); /* every big buffer of the engine goes through the watching allocator */
    for (size_t i = 0; i < sizeof(groups) / sizeof(groups[0]); i++) {
        bool run = argc < 2;
        for (int a = 1; a < argc; a++)
            if (strcmp(argv[a], groups[i].name) == 0) run = true;
        if (!run) continue;
        int before = g_fail;
        printf("== %s\n", groups[i].name);
        groups[i].fn();
        printf("   %s\n", g_fail == before ? "ok" : "FAILED");
    }
    printf("\nbig buffers: %ld taken, %ld given back, %ld still held, %ld wrong calls\n", g_al.allocs, g_al.frees,
           g_al.live, g_al.bad);
    CHECK_INT(g_al.live, 0);
    CHECK_INT(g_al.bad, 0);
    al_uninstall();
    printf("\n%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
