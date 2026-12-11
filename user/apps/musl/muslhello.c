/* muslhello.c - the first musl-static ring-3 program on SutureOS (W4).
 *
 * This is the smallest end-to-end proof of the musl port: printf + malloc + free,
 * linked against the vendored musl 1.2.5 static libc (tools/musl/) with W4's
 * user/lib/musl_crt0.S as the entry stub. It deliberately does NOT touch files or
 * the socket API yet - tools/musl/README.md documents the measured size budget and
 * what still does not fit.
 *
 * Pass line: `[musl] hello printf n=7 strlen=64 first=A`
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void)
{
    char* p = malloc(4096);
    int n;

    if (!p) {
        printf("[musl] malloc FAILED\n");
        return 2;
    }
    memset(p, 'A', 64);
    n = printf("[musl] hello printf n=%d strlen=%d first=%c\n",
               7, (int)strlen(p), p[0]);
    free(p);
    return (n > 0) ? 0 : 3;
}
