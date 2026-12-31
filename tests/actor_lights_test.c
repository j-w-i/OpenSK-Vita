/* Every shader an actor's part can be drawn with has one with lamps in it: eyes had none, and stayed black in lamplight (#239). */
#include <stdio.h>
#include <string.h>

#include "shader_abi.h"

#define NAME(n) #n,
static const char *const k_program[] = {OSK_PROGRAM_LIST(NAME)};

static int has(const char *base, const char *lamps) {
    char n[96];
    snprintf(n, sizeof n, "%s%s_v", base, lamps);
    for (size_t i = 0; i < sizeof k_program / sizeof *k_program; i++)
        if (!strcmp(k_program[i], n)) return 1;
    return 0;
}
int main(void) {
    int seen = 0, bad = 0;
    for (size_t i = 0; i < sizeof k_program / sizeof *k_program; i++) {
        const char *n = k_program[i];
        const size_t l = strlen(n);
        if ((strncmp(n, "lit_skin", 8) && strncmp(n, "litnm_skin", 10)) || strcmp(n + l - 2, "_v") || strstr(n, "_pl")) continue;
        char base[96];
        snprintf(base, sizeof base, "%.*s", (int)(l - 2), n);
        seen++;
        if (has(base, "_pl2") || has(base, "_pl4") || has(base, "_plv")) continue;
        printf("FAIL %s: no lamp lights what is drawn with it\n", n);
        bad++;
    }
    if (seen < 8) printf("FAIL only %d actor programs found\n", seen), bad++;
    printf("actor_lights_test: %d programs, %d without lamps\n", seen, bad);
    return bad != 0;
}
