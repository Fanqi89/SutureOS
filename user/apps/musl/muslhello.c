/* muslhello.c - the first musl-static ring-3 program on SutureOS (W4).
 *
 * Staged on purpose: every step writes a marker with musl's own write() before it
 * touches the next libc feature, so a fault (#PF -> exit 142) tells us *where*
 * musl's startup stops instead of just "it crashed". The printf line is the
 * acceptance's pass string:
 *
 *   [musl] hello printf n=7 strlen=64 first=A
 *
 * Link: tools/musl/build_musl_win.py -> libc.a, user/lib/musl_crt0.S -> _start.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SAY(s) write(1, s, sizeof(s) - 1)

int main(void)
{
    char* p;
    int n;

    SAY("[musl] stage1 write ok\n");

    p = malloc(4096);
    if (!p) {
        SAY("[musl] stage2 malloc FAIL\n");
        return 2;
    }
    SAY("[musl] stage2 malloc ok\n");

    memset(p, 'A', 64);
    SAY("[musl] stage3 memset ok\n");

    n = printf("[musl] hello printf n=%d strlen=%d first=%c\n",
               7, (int)strlen(p), p[0]);
    SAY("[musl] stage4 printf done\n");

    free(p);
    SAY("[musl] stage5 free ok\n");
    return (n > 0) ? 0 : 3;
}
