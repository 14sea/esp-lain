/* The sal command line on the host: run one script file, used to test the interpreter.
 *   sal [-i instruction limit] [-m memory limit in bytes] [-g] file.lua
 *   -g: run garbage collection on every instruction (to find collector bugs)
 * Exit codes: 0 normal, 1 script error, 2 usage or file read error, 3 limit exceeded
 */
#include "sal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    sal_Config cfg;
    sal_State *S;
    const char *path = NULL;
    long long budget = 0;
    int stress = 0, i, st;
    FILE *f;
    char *src;
    long size;

    memset(&cfg, 0, sizeof cfg);
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-i") == 0 && i + 1 < argc)
            budget = atoll(argv[++i]);
        else if (strcmp(argv[i], "-m") == 0 && i + 1 < argc)
            cfg.mem_limit = (size_t)atoll(argv[++i]);
        else if (strcmp(argv[i], "-g") == 0)
            stress = 1;
        else
            path = argv[i];
    }
    if (!path) {
        fprintf(stderr, "usage: sal [-i instructions] [-m bytes] [-g] file.lua\n");
        return 2;
    }
    f = fopen(path, "rb");
    if (!f) {
        perror(path);
        return 2;
    }
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    src = malloc((size_t)size + 1);
    if (!src || fread(src, 1, (size_t)size, f) != (size_t)size) {
        fprintf(stderr, "%s: read error\n", path);
        return 2;
    }
    fclose(f);

    S = sal_open(&cfg);
    if (!S) {
        fprintf(stderr, "sal: cannot create state\n");
        return 2;
    }
    if (budget)
        sal_setbudget(S, budget);
    if (stress)
        sal_gcstress(S, 1);
    {
        const char *name = strrchr(path, '/');
        st = sal_dostring(S, src, (size_t)size, name ? name + 1 : path);
    }
    if (st != SAL_OK) {
        const char *msg = sal_tolstring(S, -1, NULL);
        fflush(stdout);
        fprintf(stderr, "%s: %s\n", st == SAL_ERRLIMIT ? "limit" : st == SAL_ERRSYNTAX ? "syntax error" : "error",
                msg ? msg : "(error value is not a string)");
    }
    sal_close(S);
    free(src);
    return st == SAL_OK ? 0 : st == SAL_ERRLIMIT ? 3 : 1;
}
